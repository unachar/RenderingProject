#include "samplegraphs.h"

namespace GeoTool
{
    using namespace GeoNodes;
    namespace
    {
        using B = GraphBuilder;
        using Port = B::Port;
        constexpr double kAdd = 0, kSub = 1, kMul = 2, kDiv = 3, kMin = 8, kFloor = 14, kModulo = 17, kSine = 18;

        Port Math(B& b, double op, const Port& a, float x, float y, float value = 0)
        {
            const Port m = b.Add("math", x, y);
            b.Prop(m, "operation", op);
            if (op != kFloor && op != kSine)
                b.Set(m, "b", value);
            b.Link(a, m, "a");
            return m;
        }
        Port Math(B& b, double op, const Port& a, const Port& c, float x, float y)
        {
            const Port m = Math(b, op, a, x, y);
            b.Link(c, m, "b");
            return m;
        }
        Port Material(B& b, const Port& g, const char* name, float x, float y)
        {
            const Port m = b.Add("set_material", x, y);
            b.Set(m, "material", name).Link(g, m, "geometry");
            return m;
        }
        Port Move(B& b, const Port& g, Float3 t, Float3 r, Float3 s, float x, float y)
        {
            const Port m = b.Add("transform_geometry", x, y);
            b.Set(m, "translation", t).Set(m, "rotation", r).Set(m, "scale", s).Link(g, m, "geometry");
            return m;
        }
        Port Join(B& b, std::initializer_list<Port> parts, float x, float y)
        {
            const Port j = b.Add("join_geometry", x, y);
            for (const auto& p : parts)
                b.Link(p, j, "geometry");
            return j;
        }
        Port Box(B& b, Float3 size, Float3 center, const char* material, float x, float y)
        {
            const Port c = b.Add("mesh_cube", x, y);
            b.Set(c, "size", size);
            return Material(b, Move(b, c, center, {}, Float3(1.0f), x + 200, y), material, x + 400, y);
        }

        // 上の座標は 200px 刻みで書いてあるので、ノードの大きさに合わせて広げる
        Document Spaced(Document d)
        {
            for (auto& g : d.Graphs)
                for (auto& n : g.Nodes)
                    n.Position = {n.Position.x * 1.16f, n.Position.y * 1.32f};
            return d;
        }

        // ============================================================ 01 Forest
        Port Conifer(B& b, float x, float y, float height, float width, int seed)
        {
            const Port trunk = b.Add("mesh_cone", x, y);
            b.Set(trunk, "radius_bottom", height * 0.035f).Set(trunk, "radius_top", height * 0.008f).Set(trunk, "height", height).Set(trunk, "segments", 7.f);
            const Port bark = Material(b, Move(b, trunk, {0, height * 0.5f, 0}, {}, Float3(1.0f), x + 200, y), "builtin:Bark", x + 400, y);
            // 円錐の葉を上へ行くほど小さく積む：線の上の点へ配置する
            const Port line = b.Add("curve_line", x, y + 230), points = b.Add("curve_to_points", x + 200, y + 230), leaf = b.Add("mesh_cone", x, y + 420), noise = b.Add("perlin_noise", x, y + 620), ragged = b.Add("displacement", x + 200, y + 420),
                       parameter = b.Add("index", x + 200, y + 620);
            b.Set(line, "start", Float3{0, height * 0.24f, 0}).Set(line, "end", Float3{0, height * 0.9f, 0});
            b.Set(points, "count", 8.f).Link(line, points, "curve");
            b.Set(leaf, "radius_bottom", width).Set(leaf, "height", height * 0.32f).Set(leaf, "segments", 11.f).Set(leaf, "rings", 2.f);
            b.Set(noise, "scale", 3.1f).Set(noise, "seed", float(seed));
            b.Set(ragged, "scale", width * 0.7f).Link(leaf, ragged, "geometry").Link(noise, ragged, "height");
            const Port green = Material(b, ragged, "builtin:Leaves", x + 400, y + 420);
            const Port shrink = b.Add("map_range", x + 400, y + 620), place = b.Add("instance_on_points", x + 600, y + 230), spin = Math(b, kMul, parameter, x + 400, y + 830, 2.4f), turn = b.Add("combine_xyz", x + 600, y + 830);
            b.Set(shrink, "from_max", 7.f).Set(shrink, "to_min", 1.f).Set(shrink, "to_max", 0.22f).Link(parameter, shrink, "value").Link(spin, turn, "y");
            b.Link(points, place, "points").Link(green, place, "instance").Link(shrink, place, "scale").Link(turn, place, "rotation");
            const Port solid = b.Add("realize_instances", x + 800, y + 230);
            b.Link(place, solid, "geometry");
            return Join(b, {bark, solid}, x + 1000, y);
        }

        Document Forest()
        {
            B b;
            b.Doc.Root().Name = "Procedural Forest";
            const Port density = b.Parameter("trees", "Tree Density", SocketType::Float, {0.42f, 0, 0, 1}, 0, 3), seed = b.Parameter("seed", "Seed", SocketType::Int, {4, 0, 0, 1}, 0, 1000),
                       relief = b.Parameter("relief", "Terrain Height", SocketType::Float, {9, 0, 0, 1}, 0, 40);
            // 地形
            const Port noise = b.Add("terrain_noise", -200, 0), field = b.Add("height_field", 20, 0), erosion = b.Add("terrain_erosion", 240, 0);
            b.Set(noise, "scale", 0.032f).Set(noise, "roughness", 0.48f).Link(seed, noise, "seed").Prop(noise, "style", 2);
            b.Set(field, "size", 60.f).Set(field, "resolution", 257.f).Link(noise, field, "height").Link(relief, field, "scale");
            b.Set(erosion, "rain", 1.2f).Link(field, erosion, "terrain");
            const Port altitude = b.Add("altitude_mask", 240, 260), moisture = b.Add("perlin_noise", 240, 440), climate = b.Add("biome_distribution", 460, 260), color = b.Add("attribute_to_material", 680, 0);
            const Port sea = Math(b, kSub, b.Out(altitude, "altitude"), 340, 340, 1.1f);
            b.Set(moisture, "scale", 0.05f).Set(climate, "altitude_range", 16.f).Set(climate, "temperature", 0.62f).Link(sea, climate, "altitude").Link(moisture, climate, "moisture");
            b.Link(erosion, color, "geometry").Link(b.Out(climate, "color"), color, "color");
            const Port ground = Material(b, color, "builtin:Terrain", 900, 0);
            // 樹木（3 種類）
            const Port a = Conifer(b, -200, 900, 3.0f, 0.62f, 1), c = Conifer(b, -200, 2000, 3.9f, 0.7f, 2), d = Conifer(b, -200, 3100, 2.1f, 0.6f, 3);
            const Port kinds = b.Add("geometry_to_instance", 1100, 1000);
            b.Link(a, kinds, "geometry").Link(c, kinds, "geometry").Link(d, kinds, "geometry");
            const Port vegetation = b.Add("vegetation_distribution", 460, 560), scatter = b.Add("distribute_points_on_faces", 900, 400), pick = b.Add("random_value", 900, 760), plant = b.Add("instance_on_points", 1320, 400), vary = b.Add("randomize_instances", 1540, 400);
            b.Set(vegetation, "altitude_min", 1.4f).Set(vegetation, "altitude_max", 8.5f).Set(vegetation, "max_slope", 0.72f).Set(vegetation, "clump_scale", 0.07f).Set(vegetation, "clumping", 0.85f).Link(density, vegetation, "density");
            b.Prop(scatter, "method", 1).Set(scatter, "distance", 0.75f).Link(erosion, scatter, "mesh").Link(vegetation, scatter, "density").Link(seed, scatter, "seed");
            b.Prop(pick, "type", 1).Set(pick, "min", 0.f).Set(pick, "max", 2.f);
            b.Set(plant, "pick", 1.f).Link(scatter, plant, "points").Link(kinds, plant, "instance").Link(pick, plant, "index");
            b.Set(vary, "rotation", Float3{0.05f, kPi, 0.05f}).Set(vary, "scale_min", 0.55f).Set(vary, "scale_max", 1.25f).Link(plant, vary, "instances");
            const Port tint = b.Add("random_value", 1540, 760), tinted = b.Add("store_named_attribute", 1760, 400), ramp = b.Add("color_ramp", 1540, 980);
            b.Set(tint, "seed", 11.f).Points(ramp, "ramp", {0, 0.75f, 0.85f, 0.7f, 1, 0.5f, 1, 1, 1, 1, 1, 1.35f, 1.15f, 0.75f, 1}).Link(tint, ramp, "factor");
            b.Text(tinted, "name", "color").Prop(tinted, "type", 4).Prop(tinted, "domain", 5).Link(vary, tinted, "geometry").Link(ramp, tinted, "value");
            // 岩
            const Port ico = b.Add("mesh_icosphere", 460, 1500), rough = b.Add("ridged_noise", 460, 1700), stone = b.Add("displacement", 680, 1500), flat = b.Add("set_normal", 900, 1500);
            b.Set(ico, "subdivisions", 3.f).Set(rough, "scale", 1.7f).Set(rough, "detail", 4.f).Set(stone, "scale", 0.32f).Set(stone, "midlevel", 0.35f).Prop(flat, "mode", 1);
            b.Link(ico, stone, "geometry").Link(rough, stone, "height").Link(stone, flat, "geometry");
            const Port rockMaterial = Material(b, flat, "builtin:Rock", 1100, 1500);
            const Port rocks = b.Add("rock_distribution", 460, 1950), rockPoints = b.Add("distribute_points_on_faces", 900, 1750), rockPlace = b.Add("instance_on_points", 1320, 1500), rockVary = b.Add("randomize_instances", 1540, 1500);
            b.Set(rocks, "density", 0.32f).Set(rocks, "altitude_min", 0.6f).Link(erosion, rockPoints, "mesh").Link(rocks, rockPoints, "density").Set(rockPoints, "seed", 21.f);
            b.Link(rockPoints, rockPlace, "points").Link(rockMaterial, rockPlace, "instance").Link(b.Out(rockPoints, "rotation"), rockPlace, "rotation");
            b.Set(rockVary, "rotation", Float3(kPi)).Set(rockVary, "scale_min", 0.12f).Set(rockVary, "scale_max", 0.75f).Link(rockPlace, rockVary, "instances");
            // 草むら
            const Port blade = b.Add("mesh_cone", 460, 2300), tuftPoints = b.Add("points", 460, 2500), lean = b.Add("random_value", 460, 2720), tuft = b.Add("instance_on_points", 680, 2300), tuftSolid = b.Add("realize_instances", 900, 2300);
            b.Set(blade, "radius_bottom", 0.018f).Set(blade, "height", 0.34f).Set(blade, "segments", 3.f);
            b.Set(tuftPoints, "count", 9.f).Prop(lean, "type", 2).Set(lean, "min", Float3{-0.6f, 0, -0.6f}).Set(lean, "max", Float3{0.6f, 3, 0.6f});
            const Port offset = b.Add("vector_math", 680, 2520);
            b.Prop(offset, "operation", 2).Set(offset, "b", Float3{0.13f, 0, 0.13f}).Link(lean, offset, "a").Link(offset, tuftPoints, "position");
            b.Link(tuftPoints, tuft, "points").Link(Move(b, blade, {0, 0.17f, 0}, {}, Float3(1.0f), 460, 2140), tuft, "instance").Link(lean, tuft, "rotation").Link(tuft, tuftSolid, "geometry");
            const Port grass = b.Add("vegetation_distribution", 900, 2520), grassPoints = b.Add("distribute_points_on_faces", 1100, 2300), grassPlace = b.Add("instance_on_points", 1320, 2300), grassVary = b.Add("randomize_instances", 1540, 2300);
            b.Set(grass, "density", 7.f).Set(grass, "altitude_min", 1.3f).Set(grass, "altitude_max", 7.f).Set(grass, "max_slope", 0.6f).Set(grass, "clump_scale", 0.2f).Set(grass, "seed", 5.f);
            b.Link(erosion, grassPoints, "mesh").Link(grass, grassPoints, "density").Link(grassPoints, grassPlace, "points").Link(Material(b, tuftSolid, "builtin:Grass", 1100, 2140), grassPlace, "instance").Link(b.Out(grassPoints, "rotation"), grassPlace, "rotation");
            b.Link(grassPlace, grassVary, "instances");
            b.Finish(Join(b, {ground, tinted, rockVary, grassVary}, 2000, 400));
            b.Doc.Root().Find(b.Output().Node)->Position = {2240, 400};
            b.Doc.Root().Find(b.Input().Node)->Position = {-480, 0};
            b.Frame("地形", {noise, field, erosion, altitude, moisture, climate, color, ground});
            b.Frame("樹木の配置", {scatter, pick, plant, vary, tint, tinted, ramp});
            b.Frame("岩", {ico, rough, stone, flat, rockMaterial, rocks, rockPoints, rockPlace, rockVary});
            b.Frame("草", {blade, tuftPoints, lean, tuft, tuftSolid, grass, grassPoints, grassPlace, grassVary});
            return Spaced(b.Doc);
        }

        // ============================================================ 02 Architecture
        Document Architecture()
        {
            B b;
            Graph facade; // 壁面 1 枚：列 × 階の格子に部品を並べるグループ
            facade.Id = "facade", facade.Name = "Facade";
            facade.Inputs = {{"module", "Module", SocketType::Instances, {}, 0, 0}, {"columns", "Columns", SocketType::Int, {{5, 5, 5, 1}, ""}, 1, 100}, {"floors", "Floors", SocketType::Int, {{6, 6, 6, 1}, ""}, 1, 200},
                             {"bay", "Bay Width", SocketType::Float, {{3, 3, 3, 1}, ""}, 0.1f, 100}, {"height", "Floor Height", SocketType::Float, {{3.2f, 3.2f, 3.2f, 1}, ""}, 0.1f, 100}, {"seed", "Seed", SocketType::Int, {}, 0, 1000}};
            facade.Outputs = {{"instances", "Instances", SocketType::Instances, {}, 0, 0}};
            b.Doc.Graphs.push_back(facade);
            b.GraphId = "facade";
            {
                const Port in{b.Doc.AddNode("facade", "group_input", {-500, 0}), ""}, out{b.Doc.AddNode("facade", "group_output", {1100, 0}), ""};
                const auto input = [&](const char* s) { return Port{in.Node, s}; };
                const Port count = Math(b, kMul, input("columns"), input("floors"), -200, 0), index = b.Add("index", -200, 200);
                const Port column = Math(b, kModulo, index, input("columns"), 0, 200), row = Math(b, kFloor, Math(b, kDiv, index, input("columns"), 0, 400), 200, 400);
                const Port half = Math(b, kMul, Math(b, kSub, input("columns"), 0, 600, 1), 200, 600, 0.5f);
                const Port x = Math(b, kMul, Math(b, kSub, column, half, 400, 200), input("bay"), 600, 200), y = Math(b, kMul, row, input("height"), 400, 400);
                const Port position = b.Add("combine_xyz", 600, 420), points = b.Add("points", 700, 0), pick = b.Add("random_value", 700, 240), place = b.Add("instance_on_points", 900, 0);
                b.Link(x, position, "x").Link(y, position, "y").Link(count, points, "count").Link(position, points, "position");
                b.Prop(pick, "type", 1).Set(pick, "max", 2.f).Link(input("seed"), pick, "seed");
                b.Set(place, "pick", 1.f).Link(points, place, "points").Link(input("module"), place, "instance").Link(pick, place, "index").Link(place, out, "instances");
            }
            b.GraphId = "main";
            b.Doc.Root().Name = "Procedural Architecture";
            const Port floors = b.Parameter("floors", "Floors", SocketType::Int, {7, 0, 0, 1}, 1, 60), front = b.Parameter("front", "Front Bays", SocketType::Int, {5, 0, 0, 1}, 1, 30), side = b.Parameter("side", "Side Bays", SocketType::Int, {3, 0, 0, 1}, 1, 30),
                       seed = b.Parameter("seed", "Seed", SocketType::Int, {3, 0, 0, 1}, 0, 1000);
            const float bay = 2.6f, height = 3.1f;
            // 窓の部品 3 種：共通の枠とガラス、バルコニー付き、よろい戸付き。原点は階の床の中央、外向きが -Z
            const Port wallLow = Box(b, {bay, 0.9f, 0.3f}, {0, 0.45f, 0}, "builtin:Plaster", -200, 0), wallHigh = Box(b, {bay, 0.5f, 0.3f}, {0, height - 0.25f, 0}, "builtin:Plaster", -200, 170),
                       wallLeft = Box(b, {0.62f, height, 0.3f}, {-bay / 2 + 0.31f, height / 2, 0}, "builtin:Plaster", -200, 340), wallRight = Box(b, {0.62f, height, 0.3f}, {bay / 2 - 0.31f, height / 2, 0}, "builtin:Plaster", -200, 510),
                       glass = Box(b, {bay - 1.2f, 1.75f, 0.05f}, {0, 1.76f, 0.06f}, "builtin:Glass", -200, 680), sill = Box(b, {bay - 1.0f, 0.09f, 0.5f}, {0, 0.93f, -0.1f}, "builtin:Concrete", -200, 850),
                       mullion = Box(b, {0.07f, 1.75f, 0.1f}, {0, 1.76f, 0}, "builtin:Metal", -200, 1020), transom = Box(b, {bay - 1.2f, 0.07f, 0.1f}, {0, 2.15f, 0}, "builtin:Metal", -200, 1190),
                       lintel = Box(b, {bay - 0.9f, 0.16f, 0.42f}, {0, 2.68f, -0.06f}, "builtin:Concrete", -200, 1360);
            const Port window = Join(b, {wallLow, wallHigh, wallLeft, wallRight, glass, sill, mullion, transom, lintel}, 480, 300);
            const Port slab = Box(b, {bay - 0.5f, 0.14f, 1.1f}, {0, 0.07f, -0.65f}, "builtin:Concrete", -200, 1560), rail = Box(b, {bay - 0.5f, 0.06f, 0.06f}, {0, 1.0f, -1.16f}, "builtin:Metal", -200, 1730);
            // 手すりの縦棒は点の列に並べる
            const Port bars = b.Add("points", 0, 1960), barIndex = b.Add("index", -400, 1960), barX = b.Add("map_range", -200, 1960), barPosition = b.Add("combine_xyz", -200, 2200), bar = b.Add("mesh_cube", 0, 2160), barPlace = b.Add("instance_on_points", 220, 1960), barSolid = b.Add("realize_instances", 420, 1960);
            b.Set(bars, "count", 15.f).Set(barX, "from_max", 14.f).Set(barX, "to_min", -(bay - 0.6f) / 2).Set(barX, "to_max", (bay - 0.6f) / 2).Set(barPosition, "y", 0.55f).Set(barPosition, "z", -1.16f).Set(bar, "size", Float3{0.03f, 0.9f, 0.03f});
            b.Link(barIndex, barX, "value").Link(barX, barPosition, "x").Link(barPosition, bars, "position").Link(bars, barPlace, "points").Link(bar, barPlace, "instance").Link(barPlace, barSolid, "geometry");
            const Port balcony = Join(b, {window, slab, rail, Material(b, barSolid, "builtin:Metal", 620, 1960)}, 860, 1560);
            const Port shutterLeft = Box(b, {0.55f, 1.75f, 0.06f}, {-bay / 2 + 0.33f, 1.76f, -0.18f}, "builtin:Roof", -200, 2500), shutterRight = Box(b, {0.55f, 1.75f, 0.06f}, {bay / 2 - 0.33f, 1.76f, -0.18f}, "builtin:Roof", -200, 2670);
            const Port shutters = Join(b, {window, shutterLeft, shutterRight}, 480, 2500);
            const Port parts = b.Add("geometry_to_instance", 1060, 300);
            b.Link(window, parts, "geometry").Link(balcony, parts, "geometry").Link(shutters, parts, "geometry");
            // 4 面に張る
            const Port width = Math(b, kMul, front, 1060, 700, bay), depth = Math(b, kMul, side, 1060, 900, bay), top = Math(b, kMul, floors, 1060, 1100, height);
            const auto face = [&](const Port& columns, const Port& distance, float angle, int salt, float y) {
                const Port g = b.Add("group", 1300, y);
                b.Node(g.Node).Group = "facade";
                const Port s = Math(b, kAdd, seed, 1300, y + 260, float(salt)), halfway = Math(b, kMul, distance, 1500, y + 180, -0.5f), offset = b.Add("combine_xyz", 1700, y + 180), move = b.Add("transform_geometry", 1700, y), turn = b.Add("transform_geometry", 1900, y);
                b.Set({g.Node, ""}, "bay", bay).Set({g.Node, ""}, "height", height).Set(turn, "rotation", Float3{0, angle, 0});
                b.Link(parts, g, "module").Link(columns, g, "columns").Link(floors, g, "floors").Link(s, g, "seed").Link(halfway, offset, "z").Link({g.Node, "instances"}, move, "geometry").Link(offset, move, "translation").Link(move, turn, "geometry");
                return turn;
            };
            const Port f0 = face(front, depth, 0, 0, 0), f1 = face(front, depth, kPi, 17, 500), f2 = face(side, width, kPi / 2, 31, 1000), f3 = face(side, width, -kPi / 2, 47, 1500);
            // 柱・蛇腹・屋根
            const Port pillar = b.Add("mesh_cylinder", 1300, 2100), corners = b.Add("mesh_grid", 1300, 2300), pillarSize = b.Add("combine_xyz", 1300, 2520), pillars = b.Add("instance_on_points", 1700, 2100);
            b.Set(pillar, "radius", 0.34f).Set(pillar, "segments", 20.f).Set(corners, "vx", 2.f).Set(corners, "vz", 2.f).Set(pillarSize, "x", 1.f).Set(pillarSize, "z", 1.f);
            b.Link(width, corners, "size_x").Link(depth, corners, "size_z").Link(Math(b, kAdd, top, 1100, 2520, 0.5f), pillarSize, "y");
            b.Link(corners, pillars, "points").Link(Material(b, Move(b, pillar, {0, 0.5f, 0}, {}, Float3(1.0f), 1500, 2300), "builtin:Concrete", 1500, 2100), pillars, "instance").Link(pillarSize, pillars, "scale");
            const auto plate = [&](float grow, float thickness, float lift, const char* material, float y) {
                const Port size = b.Add("combine_xyz", 1500, y), c = b.Add("mesh_cube", 1700, y), at = b.Add("combine_xyz", 1700, y + 200), t = b.Add("transform_geometry", 1900, y);
                b.Set(size, "y", thickness).Link(Math(b, kAdd, width, 1300, y, grow), size, "x").Link(Math(b, kAdd, depth, 1300, y + 200, grow), size, "z").Link(size, c, "size");
                b.Link(Math(b, kAdd, top, 1500, y + 200, lift), at, "y").Link(c, t, "geometry").Link(at, t, "translation");
                return Material(b, t, material, 2100, y);
            };
            const Port cornice = plate(1.1f, 0.35f, 0.17f, "builtin:Concrete", 2800), parapet = plate(0.5f, 0.7f, 0.6f, "builtin:Plaster", 3250), roof = plate(0.0f, 0.1f, 0.98f, "builtin:Roof", 3700);
            // 屋上の設備を乱数で置く
            const Port roofGrid = b.Add("mesh_grid", 2100, 4200), unit = b.Add("mesh_cube", 2100, 4420), roofPoints = b.Add("distribute_points_on_faces", 2300, 4200), units = b.Add("instance_on_points", 2500, 4200), unitSize = b.Add("random_value", 2300, 4480), lifted = b.Add("transform_geometry", 2700, 4200), at = b.Add("combine_xyz", 2500, 4480);
            b.Link(Math(b, kMul, width, 1900, 4200, 0.7f), roofGrid, "size_x").Link(Math(b, kMul, depth, 1900, 4400, 0.7f), roofGrid, "size_z");
            b.Prop(roofPoints, "method", 1).Set(roofPoints, "density", 0.5f).Set(roofPoints, "distance", 2.3f).Link(roofGrid, roofPoints, "mesh").Link(seed, roofPoints, "seed");
            b.Prop(unitSize, "type", 2).Set(unitSize, "min", Float3{0.8f, 0.7f, 0.7f}).Set(unitSize, "max", Float3{1.9f, 1.6f, 1.6f});
            b.Link(roofPoints, units, "points").Link(Material(b, Move(b, unit, {0, 0.5f, 0}, {}, Float3(1.0f), 2300, 4700), "builtin:Metal", 2500, 4700), units, "instance").Link(unitSize, units, "scale");
            b.Link(Math(b, kAdd, top, 2300, 4900, 1.0f), at, "y").Link(units, lifted, "geometry").Link(at, lifted, "translation");
            // 1 階の土台と地面
            const Port ground = b.Add("mesh_plane", 2300, 5200);
            b.Set(ground, "size_x", 46.f).Set(ground, "size_z", 46.f);
            b.Finish(Join(b, {f0, f1, f2, f3, pillars, cornice, parapet, roof, lifted, Material(b, ground, "builtin:Concrete", 2500, 5200)}, 3000, 1000));
            b.Doc.Root().Find(b.Output().Node)->Position = {3250, 1000}, b.Doc.Root().Find(b.Input().Node)->Position = {-700, 700};
            b.Frame("窓の部品", {wallLow, transom, lintel, window, glass});
            b.Frame("手すり", {bars, barIndex, barX, barPosition, bar, barPlace, barSolid});
            b.Frame("屋上", {roofGrid, unit, roofPoints, units, unitSize, lifted, at});
            return Spaced(b.Doc);
        }

        // ============================================================ 03 Rock
        Document Rock()
        {
            B b;
            b.Doc.Root().Name = "Procedural Rock";
            const Port seed = b.Parameter("seed", "Seed", SocketType::Int, {2, 0, 0, 1}, 0, 1000), rough = b.Parameter("roughness", "Roughness", SocketType::Float, {0.3f, 0, 0, 1}, 0, 1.5f), voxel = b.Parameter("detail", "Voxel Size", SocketType::Float, {0.022f, 0, 0, 1}, 0.008f, 0.2f);
            const Port core = b.Add("sdf_box", -200, 0), lump = b.Add("sdf_sphere", -200, 260), cut = b.Add("sdf_box", -200, 460), blend = b.Add("sdf_smooth_boolean", 200, 0), carve = b.Add("sdf_smooth_boolean", 400, 0);
            b.Set(core, "size", Float3{1.7f, 1.15f, 1.35f}).Set(core, "rounding", 0.3f).Set(lump, "radius", 0.62f).Set(lump, "center", Float3{0.5f, 0.4f, 0.15f}).Set(blend, "smoothness", 0.45f);
            b.Set(cut, "size", Float3{1.2f, 0.9f, 2.6f}).Link(core, blend, "a").Link(Move(b, lump, {}, {}, {1, 0.9f, 1.15f}, 0, 260), blend, "b");
            b.Prop(carve, "operation", 2).Set(carve, "smoothness", 0.12f).Link(blend, carve, "a").Link(Move(b, cut, {-1.05f, 0.62f, 0}, {0.2f, 0.3f, 0.65f}, Float3(1.0f), 0, 460), carve, "b");
            // 大きな割れ目 → 地層 → 細かい凹凸 の順に重ねる
            const Port warp = b.Add("domain_warp", -200, 760), ridge = b.Add("ridged_noise", 200, 760), big = b.Add("sdf_displacement", 600, 0), position = b.Add("position", -200, 1080), split = b.Add("separate_xyz", 0, 1080), layerNoise = b.Add("perlin_noise", 0, 1260);
            b.Set(warp, "scale", 1.1f).Set(warp, "strength", 0.35f).Link(seed, warp, "seed").Set(ridge, "scale", 0.95f).Set(ridge, "detail", 6.f).Link(warp, ridge, "vector").Link(seed, ridge, "seed");
            b.Set(big, "midlevel", 0.35f).Link(carve, big, "sdf").Link(ridge, big, "height").Link(rough, big, "amount");
            b.Set(layerNoise, "scale", 1.3f).Link(position, split, "vector");
            const Port strata = Math(b, kSine, Math(b, kMul, Math(b, kAdd, b.Out(split, "y"), Math(b, kMul, layerNoise, 200, 1260, 0.5f), 400, 1080), 600, 1080, 21), 800, 1080), layers = b.Add("sdf_displacement", 800, 0);
            b.Set(layers, "midlevel", 0.f).Set(layers, "amount", 0.012f).Link(big, layers, "sdf").Link(strata, layers, "height");
            const Port fine = b.Add("fbm", 800, 500), detail = b.Add("sdf_displacement", 1000, 0), mesh = b.Add("sdf_to_mesh", 1200, 0), smooth = b.Add("smooth_geometry", 1400, 0);
            b.Set(fine, "scale", 7.f).Set(detail, "amount", 0.045f).Link(layers, detail, "sdf").Link(fine, detail, "height").Link(detail, mesh, "sdf").Link(voxel, mesh, "voxel_size").Set(smooth, "iterations", 1.f).Set(smooth, "factor", 0.35f).Link(mesh, smooth, "geometry");
            // 岩肌の色と苔（上を向いた面）
            const Port tone = b.Add("fbm", 1200, 400), ramp = b.Add("color_ramp", 1400, 400), slope = b.Add("slope_mask", 1200, 760), patches = b.Add("perlin_noise", 1200, 960), paint = b.Add("attribute_to_material", 1800, 0);
            b.Set(tone, "scale", 2.6f).Points(ramp, "ramp", {0.3f, 0.55f, 0.5f, 0.46f, 1, 0.5f, 1, 0.95f, 0.88f, 1, 0.72f, 1.5f, 1.4f, 1.25f, 1}).Link(tone, ramp, "factor").Link(smooth, paint, "geometry").Link(ramp, paint, "color");
            b.Set(slope, "max", 0.75f).Set(slope, "falloff", 0.25f).Set(patches, "scale", 2.2f);
            const Port moss = b.Add("compare", 1600, 760), base = Material(b, paint, "builtin:Rock", 2000, 0), mossy = b.Add("set_material", 2200, 0);
            b.Set(moss, "b", 0.52f).Link(Math(b, kMul, slope, patches, 1400, 760), moss, "a").Set(mossy, "material", "builtin:Mossy Rock").Link(base, mossy, "geometry").Link(moss, mossy, "selection");
            b.Finish(mossy);
            b.Doc.Root().Find(b.Output().Node)->Position = {2420, 0}, b.Doc.Root().Find(b.Input().Node)->Position = {-480, 700};
            b.Frame("基本の形（SDF）", {core, lump, cut, blend, carve});
            b.Frame("色と苔", {tone, ramp, slope, patches, paint, moss, base, mossy});
            return Spaced(b.Doc);
        }

        // ============================================================ 04 Planet
        Document Planet()
        {
            B b;
            b.Doc.Root().Name = "Procedural Planet";
            const Port seed = b.Parameter("seed", "Seed", SocketType::Int, {12, 0, 0, 1}, 0, 1000), sea = b.Parameter("sea", "Sea Level", SocketType::Float, {0.5f, 0, 0, 1}, 0.2f, 0.8f), mountains = b.Parameter("mountains", "Mountain Height", SocketType::Float, {0.085f, 0, 0, 1}, 0, 0.3f),
                       detail = b.Parameter("detail", "Max Subdivisions", SocketType::Int, {7, 0, 0, 1}, 2, 9);
            const Port sphere = b.Add("planet_sphere", -200, 0), craters = b.Add("crater_generator", -200, 300), shape = b.Add("planet_displacement", 100, 0);
            b.Set(sphere, "lod", 1.f).Set(sphere, "viewer", Float3{0, 0, 3.2f}).Set(sphere, "pixels", 3.f).Link(detail, sphere, "subdivisions");
            b.Prop(craters, "surface", 1).Set(craters, "count", 34.f).Set(craters, "radius_min", 0.02f).Set(craters, "radius_max", 0.1f).Set(craters, "depth", 0.07f).Link(seed, craters, "seed");
            b.Set(shape, "continent", 1.7f).Set(shape, "detail", 10.f).Link(sphere, shape, "geometry").Link(seed, shape, "seed").Link(sea, shape, "sea").Link(mountains, shape, "mountains").Link(craters, shape, "extra");
            // 気候：緯度で気温、ノイズで湿度
            const Port normal = b.Add("position", 100, 420), direction = b.Add("vector_math", 100, 560), axes = b.Add("separate_xyz", 300, 420), wobble = b.Add("fbm", 300, 620), heat = b.Add("map_range", 700, 420), wet = b.Add("fbm", 500, 780), biome = b.Add("biome_distribution", 900, 420), paint = b.Add("attribute_to_material", 1100, 0);
            b.Prop(direction, "operation", 8).Link(normal, direction, "a").Link(direction, axes, "vector").Set(wobble, "scale", 3.f).Set(wet, "scale", 2.4f).Link(seed, wet, "seed");
            const Port latitude = b.Add("math", 500, 420);
            b.Prop(latitude, "operation", 7).Link(b.Out(axes, "y"), latitude, "a");
            const Port cooled = Math(b, kAdd, latitude, Math(b, kMul, wobble, 500, 620, 0.3f), 600, 560);
            b.Set(heat, "from_min", 0.3f).Set(heat, "from_max", 1.12f).Set(heat, "to_min", 0.95f).Set(heat, "to_max", 0.02f).Link(cooled, heat, "value");
            b.Set(biome, "altitude_range", 0.13f).Link(b.Out(shape, "altitude"), biome, "altitude").Link(heat, biome, "temperature").Link(wet, biome, "moisture").Link(normal, biome, "up");
            b.Link(shape, paint, "geometry").Link(b.Out(biome, "color"), paint, "color");
            const Port land = Material(b, paint, "builtin:Terrain", 1300, 0), ocean = b.Add("set_material", 1500, 0);
            b.Set(ocean, "material", "builtin:Water").Link(land, ocean, "geometry").Link(b.Out(shape, "ocean"), ocean, "selection");
            // 森：バイオーム 4 の場所だけ
            const Port isForest = b.Add("compare", 1100, 700), forestDensity = Math(b, kMul, isForest, 1300, 700, 2600), points = b.Add("distribute_points_on_faces", 1500, 500), tree = b.Add("mesh_cone", 1300, 960), trees = b.Add("instance_on_points", 1700, 500), size = b.Add("random_value", 1500, 860);
            b.Prop(isForest, "operation", 4).Set(isForest, "b", 4.f).Set(isForest, "epsilon", 0.1f).Link(biome, isForest, "a").Link(shape, points, "mesh").Link(forestDensity, points, "density");
            b.Set(tree, "radius_bottom", 0.0042f).Set(tree, "height", 0.016f).Set(tree, "segments", 5.f).Set(size, "min", 0.6f).Set(size, "max", 1.5f);
            b.Link(points, trees, "points").Link(Material(b, tree, "builtin:Leaves", 1500, 1060), trees, "instance").Link(b.Out(points, "rotation"), trees, "rotation").Link(size, trees, "scale");
            // 雲：惑星を包む薄い殻のボリューム
            const Port p2 = b.Add("position", 100, 1300), radius = b.Add("vector_math", 300, 1300), shellIn = b.Add("map_range", 500, 1300), shellOut = b.Add("map_range", 500, 1560), swirl = b.Add("domain_warp", 300, 1560), cover = b.Add("fbm", 700, 1560), cloudShape = b.Add("map_range", 900, 1560), density = b.Add("density_field", 1300, 1300);
            b.Prop(radius, "operation", 6).Link(p2, radius, "a").Prop(shellIn, "mode", 1).Set(shellIn, "from_min", 1.05f).Set(shellIn, "from_max", 1.075f).Prop(shellOut, "mode", 1).Set(shellOut, "from_min", 1.09f).Set(shellOut, "from_max", 1.12f).Set(shellOut, "to_min", 1.f).Set(shellOut, "to_max", 0.f);
            b.Link(b.Out(radius, "value"), shellIn, "value").Link(b.Out(radius, "value"), shellOut, "value").Set(swirl, "scale", 1.5f).Set(swirl, "strength", 0.35f).Link(seed, swirl, "seed").Set(cover, "scale", 2.6f).Set(cover, "detail", 6.f).Link(swirl, cover, "vector");
            b.Prop(cloudShape, "mode", 1).Set(cloudShape, "from_min", 0.54f).Set(cloudShape, "from_max", 0.7f).Set(cloudShape, "to_max", 14.f).Link(cover, cloudShape, "value");
            b.Set(density, "min", Float3(-1.13f)).Set(density, "max", Float3(1.13f)).Set(density, "voxel_size", 0.017f).Link(Math(b, kMul, Math(b, kMul, shellIn, shellOut, 700, 1300), cloudShape, 1100, 1300), density, "density");
            b.Finish(Join(b, {ocean, trees, Material(b, density, "builtin:Cloud", 1700, 1300)}, 1950, 0));
            b.Doc.Root().Find(b.Output().Node)->Position = {2160, 0}, b.Doc.Root().Find(b.Input().Node)->Position = {-480, 100};
            b.Frame("地形", {sphere, craters, shape});
            b.Frame("気候とバイオーム", {normal, direction, axes, wobble, heat, wet, biome, latitude, cooled});
            b.Frame("植生", {isForest, forestDensity, points, tree, trees, size});
            b.Frame("雲", {p2, radius, shellIn, shellOut, swirl, cover, cloudShape, density});
            return Spaced(b.Doc);
        }

        // ============================================================ 05 Abstract SDF
        Document AbstractSdf()
        {
            B b;
            b.Doc.Root().Name = "Abstract SDF Art";
            const Port blend = b.Parameter("blend", "Smoothness", SocketType::Float, {0.16f, 0, 0, 1}, 0, 1), twist = b.Parameter("twist", "Twist", SocketType::Float, {0.55f, 0, 0, 1}, -3, 3);
            const Port time = b.Add("scene_time", -200, 900), bead = b.Add("sdf_sphere", -200, 0), ring = b.Add("sdf_torus", -200, 220), first = b.Add("sdf_smooth_boolean", 100, 0), repeat = b.Add("sdf_repetition", 300, 0), column = b.Add("sdf_capsule", 300, 260), second = b.Add("sdf_smooth_boolean", 500, 0);
            b.Set(bead, "radius", 0.23f).Set(ring, "major", 0.38f).Set(ring, "minor", 0.07f).Link(bead, first, "a").Link(Move(b, ring, {}, {kPi / 2, 0, 0}, Float3(1.0f), 100, 220), first, "b").Link(blend, first, "smoothness");
            b.Set(repeat, "spacing", Float3{1.12f, 1.12f, 1.12f}).Set(repeat, "count", Float3{1, 2, 1}).Link(first, repeat, "sdf");
            b.Set(column, "radius", 0.2f).Set(column, "height", 5.2f).Link(repeat, second, "a").Link(column, second, "b").Link(blend, second, "smoothness");
            const Port twisted = b.Add("sdf_twist", 700, 0);
            b.Link(second, twisted, "sdf").Link(twist, twisted, "angle");
            // 動く Field：時刻で座標をずらしたゆがみノイズ
            const Port drift = b.Add("combine_xyz", 100, 900), position = b.Add("position", 100, 720), moved = b.Add("vector_math", 300, 720), warp = b.Add("domain_warp", 500, 720), noise = b.Add("fbm", 700, 720), surface = b.Add("sdf_displacement", 900, 0);
            b.Link(Math(b, kMul, time, 0, 900, 0.25f), drift, "y").Link(position, moved, "a").Link(drift, moved, "b").Set(warp, "scale", 1.6f).Set(warp, "detail", 3.f).Set(warp, "strength", 0.3f).Link(moved, warp, "vector");
            b.Set(noise, "scale", 2.4f).Set(noise, "detail", 4.f).Link(warp, noise, "vector").Set(surface, "amount", 0.11f).Link(twisted, surface, "sdf").Link(noise, surface, "height");
            const Port metal = Material(b, surface, "builtin:Gold", 1100, 0);
            // 内側から光る芯と霧
            const Port core = b.Add("mesh_icosphere", 900, 400), corePoints = b.Add("curve_line", 700, 400), coreNodes = b.Add("instance_on_points", 1100, 400);
            b.Set(core, "radius", 0.1f).Set(corePoints, "start", Float3{0, -2.8f, 0}).Set(corePoints, "end", Float3{0, 2.8f, 0}).Set(corePoints, "count", 2.f);
            b.Link(corePoints, coreNodes, "points").Link(Material(b, core, "builtin:Glow Orange", 1000, 560), coreNodes, "instance");
            const Port p2 = b.Add("position", 700, 1100), axis = b.Add("vector_math", 900, 1100), distance = b.Add("vector_math", 1100, 1100), falloff = b.Add("map_range", 1300, 1100), wisps = b.Add("ridged_noise", 1100, 1320), fog = b.Add("density_field", 1700, 900);
            b.Prop(axis, "operation", 2).Set(axis, "b", Float3{1, 0.3f, 1}).Link(p2, axis, "a").Prop(distance, "operation", 6).Link(axis, distance, "a").Prop(falloff, "mode", 1).Set(falloff, "from_min", 0.5f).Set(falloff, "from_max", 1.9f).Set(falloff, "to_min", 1.f).Set(falloff, "to_max", 0.f).Link(b.Out(distance, "value"), falloff, "value");
            const Port thin = b.Add("map_range", 1300, 1320);
            b.Set(wisps, "scale", 0.8f).Set(wisps, "detail", 4.f).Link(moved, wisps, "vector").Prop(thin, "mode", 1).Set(thin, "from_min", 0.45f).Set(thin, "from_max", 0.95f).Set(thin, "to_max", 0.16f).Link(wisps, thin, "value");
            b.Set(fog, "min", Float3{-2, -3.2f, -2}).Set(fog, "max", Float3{2, 3.2f, 2}).Set(fog, "voxel_size", 0.06f).Link(Math(b, kMul, falloff, thin, 1500, 1100), fog, "density");
            b.Finish(Join(b, {metal, coreNodes, Material(b, fog, "builtin:Glow Blue", 1900, 900)}, 2100, 0));
            b.Doc.Root().Find(b.Output().Node)->Position = {2320, 0}, b.Doc.Root().Find(b.Input().Node)->Position = {-480, 0};
            b.Frame("繰り返す形", {bead, ring, first, repeat, column, second, twisted});
            b.Frame("時間で動くゆがみ", {time, drift, position, moved, warp, noise});
            b.Frame("霧", {p2, axis, distance, falloff, wisps, fog, thin});
            return Spaced(b.Doc);
        }

        // ============================================================ 06 Cave
        Document Cave()
        {
            B b;
            b.Doc.Root().Name = "Procedural Cave";
            const Port seed = b.Parameter("seed", "Seed", SocketType::Int, {7, 0, 0, 1}, 0, 1000), width = b.Parameter("width", "Tunnel Width", SocketType::Float, {1.1f, 0, 0, 1}, 0.1f, 4), voxel = b.Parameter("detail", "Voxel Size", SocketType::Float, {0.085f, 0, 0, 1}, 0.03f, 0.5f);
            // 岩盤から洞窟を削り、手前を切って中を見せる
            const Port rock = b.Add("sdf_box", -200, 0), cave = b.Add("cave_generator", -200, 260), hall = b.Add("sdf_sphere", -200, 700), hollow = b.Add("sdf_smooth_boolean", 0, 260), carve = b.Add("sdf_smooth_boolean", 200, 0), rough = b.Add("ridged_noise", 200, 300), wall = b.Add("sdf_displacement", 400, 0),
                       cutter = b.Add("sdf_box", 400, 300), open = b.Add("sdf_subtraction", 700, 0);
            b.Set(rock, "size", Float3{12, 6, 9}).Set(rock, "rounding", 0.5f).Set(cave, "size", Float3{13, 7, 10}).Set(cave, "scale", 0.2f).Set(cave, "chambers", 0.8f).Set(cave, "detail", 0.4f).Link(seed, cave, "seed").Link(width, cave, "width");
            b.Set(hall, "radius", 1.f).Set(hollow, "smoothness", 1.1f).Link(cave, hollow, "a").Link(Move(b, hall, {-0.4f, -0.5f, 0.6f}, {}, {4.1f, 1.75f, 2.9f}, 0, 700), hollow, "b");
            b.Prop(carve, "operation", 2).Set(carve, "smoothness", 0.35f).Link(rock, carve, "a").Link(hollow, carve, "b");
            b.Set(rough, "scale", 0.8f).Set(rough, "detail", 5.f).Set(wall, "amount", 0.3f).Set(wall, "midlevel", 0.3f).Link(carve, wall, "sdf").Link(rough, wall, "height");
            b.Set(cutter, "size", Float3{16, 10, 6}).Link(wall, open, "a").Link(Move(b, cutter, {0, 0, 4.3f}, {-0.25f, 0, 0}, Float3(1.0f), 600, 300), open, "b");
            const Port mesh = b.Add("sdf_to_mesh", 900, 0), tone = b.Add("fbm", 900, 300), ramp = b.Add("color_ramp", 1100, 300), paint = b.Add("attribute_to_material", 1300, 0);
            b.Link(open, mesh, "sdf").Link(voxel, mesh, "voxel_size").Set(tone, "scale", 0.9f).Points(ramp, "ramp", {0.3f, 0.7f, 0.62f, 0.55f, 1, 0.7f, 1.7f, 1.5f, 1.3f, 1}).Link(tone, ramp, "factor").Link(mesh, paint, "geometry").Link(ramp, paint, "color");
            const Port shell = Material(b, paint, "builtin:Rock", 1500, 0);
            // 洞窟の床（上向き）に岩、天井（下向き）につらら石。どちらも空洞の近くだけ
            const Port normal = b.Add("normal", 900, 760), axes = b.Add("separate_xyz", 1100, 760), floorMask = b.Add("compare", 1300, 760), roofMask = b.Add("compare", 1300, 960), height = b.Add("altitude_mask", 1100, 960);
            b.Link(normal, axes, "vector").Set(floorMask, "b", 0.75f).Link(b.Out(axes, "y"), floorMask, "a").Prop(roofMask, "operation", 0).Set(roofMask, "b", -0.7f).Link(b.Out(axes, "y"), roofMask, "a").Set(height, "min", -2.75f).Set(height, "max", 2.2f);
            const Port floorDensity = Math(b, kMul, floorMask, height, 1500, 760), roofDensity = Math(b, kMul, roofMask, height, 1500, 960);
            const Port stone = b.Add("mesh_icosphere", 1500, 1300), stoneNoise = b.Add("ridged_noise", 1500, 1480), stoneShape = b.Add("displacement", 1700, 1300), stonePoints = b.Add("distribute_points_on_faces", 1900, 760), stones = b.Add("instance_on_points", 2100, 760), stoneVary = b.Add("randomize_instances", 2300, 760);
            b.Set(stone, "subdivisions", 2.f).Set(stoneNoise, "scale", 1.6f).Set(stoneShape, "scale", 0.35f).Set(stoneShape, "midlevel", 0.35f).Link(stone, stoneShape, "geometry").Link(stoneNoise, stoneShape, "height");
            b.Link(mesh, stonePoints, "mesh").Link(Math(b, kMul, floorDensity, 1700, 760, 5), stonePoints, "density").Link(seed, stonePoints, "seed").Link(stonePoints, stones, "points").Link(Material(b, stoneShape, "builtin:Rock", 1900, 1300), stones, "instance");
            b.Set(stoneVary, "rotation", Float3(kPi)).Set(stoneVary, "scale_min", 0.06f).Set(stoneVary, "scale_max", 0.36f).Link(stones, stoneVary, "instances");
            const Port spike = b.Add("mesh_cone", 1500, 1700), spikePoints = b.Add("distribute_points_on_faces", 1900, 1700), spikes = b.Add("instance_on_points", 2100, 1700), spikeVary = b.Add("randomize_instances", 2300, 1700);
            b.Set(spike, "radius_bottom", 0.085f).Set(spike, "height", 0.75f).Set(spike, "segments", 9.f).Link(mesh, spikePoints, "mesh").Link(Math(b, kMul, roofDensity, 1700, 960, 4), spikePoints, "density");
            b.Link(spikePoints, spikes, "points").Link(Material(b, Move(b, spike, {0, -0.32f, 0}, {kPi, 0, 0}, Float3(1.0f), 1700, 1700), "builtin:Concrete", 1700, 1900), spikes, "instance").Set(spikeVary, "rotation", Float3{0.08f, kPi, 0.08f}).Set(spikeVary, "scale_min", 0.4f).Set(spikeVary, "scale_max", 1.4f).Link(spikes, spikeVary, "instances");
            // 光る結晶の群れ
            const Port crystal = b.Add("mesh_cone", 1500, 2200), clusters = b.Add("distribute_points_on_faces", 1900, 2200), crystals = b.Add("instance_on_points", 2100, 2200), crystalVary = b.Add("randomize_instances", 2300, 2200), noise = b.Add("perlin_noise", 1500, 2420), peak = b.Add("map_range", 1700, 2420);
            b.Set(crystal, "radius_bottom", 0.06f).Set(crystal, "radius_top", 0.012f).Set(crystal, "height", 0.45f).Set(crystal, "segments", 6.f).Set(noise, "scale", 0.75f).Set(noise, "seed", 9.f).Set(peak, "from_min", 0.6f).Set(peak, "from_max", 0.75f).Set(peak, "to_max", 45.f).Link(noise, peak, "value");
            b.Link(mesh, clusters, "mesh").Link(Math(b, kMul, peak, floorDensity, 1900, 2420), clusters, "density").Link(clusters, crystals, "points").Link(b.Out(clusters, "rotation"), crystals, "rotation");
            b.Link(Material(b, Move(b, crystal, {0, 0.2f, 0}, {}, Float3(1.0f), 1700, 2200), "builtin:Glow Blue", 1700, 2620), crystals, "instance").Set(crystalVary, "rotation", Float3{0.5f, kPi, 0.5f}).Set(crystalVary, "scale_min", 0.3f).Set(crystalVary, "scale_max", 1.2f).Link(crystals, crystalVary, "instances");
            b.Finish(Join(b, {shell, stoneVary, spikeVary, crystalVary}, 2550, 0));
            b.Doc.Root().Find(b.Output().Node)->Position = {2760, 0}, b.Doc.Root().Find(b.Input().Node)->Position = {-480, 200};
            b.Frame("岩盤を削る", {rock, cave, hall, hollow, carve, rough, wall, cutter, open});
            b.Frame("置く場所の条件", {normal, axes, floorMask, roofMask, height, floorDensity, roofDensity});
            b.Frame("光る結晶", {crystal, clusters, crystals, crystalVary, noise, peak});
            return Spaced(b.Doc);
        }
    }

    const std::vector<Sample>& Samples()
    {
        static const std::vector<Sample> samples{{"01_forest", "Procedural Forest", Forest, 0.7f, 0.42f, 0.62f},       {"02_architecture", "Procedural Architecture", Architecture, 0.55f, 0.3f, 0.62f},
                                                 {"03_rock", "Procedural Rock", Rock, 0.5f, 0.35f, 0.85f},            {"04_planet", "Procedural Planet", Planet, 0.6f, 0.25f, 0.66f},
                                                 {"05_abstract_sdf", "Abstract SDF Art", AbstractSdf, 0.5f, 0.2f, 0.75f}, {"06_cave", "Procedural Cave", Cave, 2.95f, 0.16f, 0.58f}};
        return samples;
    }
}
