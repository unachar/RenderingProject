// Field の入力・数学・ノイズのノード。どれも命令列に変換できるので GPU でも評価できる
#include "../procedural/noisetypes.h"
#include "graphevaluator.h"

namespace GeoNodes
{
    namespace
    {
        constexpr SocketType F = SocketType::Float, I = SocketType::Int, B = SocketType::Bool, V = SocketType::Vector, C = SocketType::Color;
        constexpr SocketUse kField = SocketUse::Field;

        struct MathOp
        {
            const char* Name;
            uint32_t Op;
            int Inputs;
        };
        // 並びは保存ファイルに入るので、追加は末尾へ
        constexpr MathOp kMath[] = {
            {"Add", GEO_OP_ADD, 2}, {"Subtract", GEO_OP_SUB, 2}, {"Multiply", GEO_OP_MUL, 2}, {"Divide", GEO_OP_DIV, 2},
            {"Multiply Add", GEO_OP_MULADD, 3}, {"Power", GEO_OP_POW, 2}, {"Square Root", GEO_OP_SQRT, 1}, {"Absolute", GEO_OP_ABS, 1},
            {"Minimum", GEO_OP_MIN, 2}, {"Maximum", GEO_OP_MAX, 2}, {"Less Than", GEO_OP_LESS, 2}, {"Greater Than", GEO_OP_LESS, 2},
            {"Sign", GEO_OP_SIGN, 1}, {"Round", GEO_OP_ROUND, 1}, {"Floor", GEO_OP_FLOOR, 1}, {"Ceil", GEO_OP_CEIL, 1},
            {"Fraction", GEO_OP_FRACT, 1}, {"Modulo", GEO_OP_MOD, 2}, {"Sine", GEO_OP_SIN, 1}, {"Cosine", GEO_OP_COS, 1},
            {"Tangent", GEO_OP_TAN, 1}, {"Arcsine", GEO_OP_ASIN, 1}, {"Arccosine", GEO_OP_ACOS, 1}, {"Arctan2", GEO_OP_ATAN2, 2},
            {"Exponent", GEO_OP_EXP, 1}, {"Logarithm", GEO_OP_LOG, 1}, {"Smoothstep", GEO_OP_SMOOTHSTEP, 3}};
        constexpr const char* kGreater = "Greater Than";

        enum class VectorOp
        {
            Add, Subtract, Multiply, Divide, Cross, Dot, Length, Distance, Normalize, Scale, Absolute, Minimum, Maximum, Floor, Fraction, Modulo, Sine, Rotate, Project, Reflect
        };
        const std::vector<const char*> kVectorNames{"Add", "Subtract", "Multiply", "Divide", "Cross Product", "Dot Product", "Length", "Distance", "Normalize", "Scale",
                                                    "Absolute", "Minimum", "Maximum", "Floor", "Fraction", "Modulo", "Sine", "Rotate", "Project", "Reflect"};

        FieldPtr Op(uint32_t op, SocketType type, std::vector<FieldPtr> in, std::initializer_list<float> p = {}) { return Fields::Op(op, type, std::move(in), p); }
        FieldPtr K(float v) { return Fields::Constant(v); }
        FieldPtr KV(float v) { return Fields::Constant(Float3(v)); }
        FieldPtr Splat(const FieldPtr& f) { return Fields::Convert(f, V); }

        // 値は [0, 1] を中心 0.5 で振れる。クランプしないので、フラクタルでは少しはみ出すことがある
        FieldPtr Noise(const FieldPtr& p, ProcStudio::Basis basis, ProcStudio::FractalType fractal, int octaves, int seed, float lacunarity, float gain, float offset = 1)
        {
            return Op(GEO_OP_NOISE, F, {p}, {float(basis), float(fractal), float(std::clamp(octaves, 1, 12)), float(seed & 0xffffff), lacunarity, gain, offset});
        }

        NodeBuilder NoiseNode(std::vector<NodeDesc>& list, const char* type, const char* name, const char* description, const char* keywords, bool fractal)
        {
            NodeBuilder b(list, type, name, "Noise", description, keywords);
            b.PositionIn().FloatIn("scale", "Scale", 1, -1000, 1000, kField).IntIn("seed", "Seed", 0, 0, 100000);
            if (fractal)
                b.IntIn("detail", "Detail", 5, 1, 12).FloatIn("roughness", "Roughness", 0.5f, 0, 1).FloatIn("lacunarity", "Lacunarity", 2, 1, 4);
            return b.Gpu();
        }
        FieldPtr ScaledPosition(ExecContext& c) { return Op(GEO_OP_MUL, V, {c.Field("vector"), Splat(c.Field("scale"))}); }

        RampTable MakeCurve(const std::vector<float>& points)
        {
            auto table = std::make_shared<std::array<Float4, GEO_LUT_SIZE>>();
            std::vector<Float2> p;
            for (size_t i = 0; i + 1 < points.size(); i += 2)
                p.push_back({points[i], points[i + 1]});
            if (p.empty())
                p = {{0, 0}, {1, 1}};
            std::stable_sort(p.begin(), p.end(), [](const Float2& a, const Float2& b) { return a.x < b.x; });
            // 単調な区間で行き過ぎない 3 次補間（Fritsch–Carlson の制限）
            std::vector<float> slope(p.size()), tangent(p.size());
            for (size_t i = 0; i + 1 < p.size(); ++i)
                slope[i] = (p[i + 1].y - p[i].y) / (std::max)(p[i + 1].x - p[i].x, 1e-5f);
            for (size_t i = 0; i < p.size(); ++i)
            {
                const float a = i ? slope[i - 1] : (p.size() > 1 ? slope[0] : 0), b = i + 1 < p.size() ? slope[i] : a;
                tangent[i] = a * b <= 0 ? 0 : 2 * a * b / (a + b);
            }
            for (uint32_t k = 0; k < GEO_LUT_SIZE; ++k)
            {
                const float x = static_cast<float>(k) / float(GEO_LUT_SIZE - 1);
                float y = x <= p.front().x ? p.front().y : p.back().y;
                for (size_t i = 0; i + 1 < p.size(); ++i)
                    if (x >= p[i].x && x <= p[i + 1].x)
                    {
                        const float h = (std::max)(p[i + 1].x - p[i].x, 1e-5f), t = (x - p[i].x) / h;
                        const float t2 = t * t, t3 = t2 * t;
                        y = (2 * t3 - 3 * t2 + 1) * p[i].y + (t3 - 2 * t2 + t) * h * tangent[i] + (3 * t2 - 2 * t3) * p[i + 1].y + (t3 - t2) * h * tangent[i + 1];
                        break;
                    }
                (*table)[k] = {y, y, y, 1};
            }
            return table;
        }
        RampTable MakeRamp(const std::vector<float>& points, int mode)
        {
            struct Stop
            {
                float T;
                Float4 Color;
            };
            std::vector<Stop> s;
            for (size_t i = 0; i + 4 < points.size(); i += 5)
                s.push_back({points[i], {points[i + 1], points[i + 2], points[i + 3], points[i + 4]}});
            if (s.empty())
                s = {{0, {0, 0, 0, 1}}, {1, {1, 1, 1, 1}}};
            std::stable_sort(s.begin(), s.end(), [](const Stop& a, const Stop& b) { return a.T < b.T; });
            auto table = std::make_shared<std::array<Float4, GEO_LUT_SIZE>>();
            for (uint32_t k = 0; k < GEO_LUT_SIZE; ++k)
            {
                const float x = static_cast<float>(k) / float(GEO_LUT_SIZE - 1);
                Float4 v = x <= s.front().T ? s.front().Color : s.back().Color;
                for (size_t i = 0; i + 1 < s.size(); ++i)
                    if (x >= s[i].T && x < s[i + 1].T)
                    {
                        float t = (x - s[i].T) / (std::max)(s[i + 1].T - s[i].T, 1e-6f);
                        t = mode == 1 ? 0 : (mode == 2 ? t * t * (3 - 2 * t) : t);
                        v = s[i].Color * (1 - t) + s[i + 1].Color * t;
                        break;
                    }
                (*table)[k] = v;
            }
            return table;
        }
    }

    void RegisterMathNodes(std::vector<NodeDesc>& list)
    {
        const auto source = [&](const char* type, const char* name, const char* description, const char* keywords, SocketType t, FieldPtr (*make)()) {
            NodeBuilder(list, type, name, "Field Input", description, keywords).Out("value", name, t, SocketUse::Source).Run([make](ExecContext& c) { c.Set("value", make()); });
        };
        source("position", "Position", "要素の位置", "座標 coordinate location", V, Fields::Position);
        source("normal", "Normal", "要素の法線（向き）", "法線 direction facing", V, Fields::Normal);
        source("index", "Index", "要素の番号（0 から）", "番号 number", I, Fields::Index);
        source("id", "ID", "安定した番号。\"id\" 属性が無ければ Index と同じ", "識別子 random stable", I, Fields::Id);

        // ---- 定数
        const auto constant = [&](const char* type, const char* name, SocketType t, const char* keywords) {
            PropertyDecl unused;
            NodeBuilder b(list, type, name, "Constant", "固定の値。複数のノードで同じ値を使うときに便利です", keywords);
            b.In("value", name, t).Out("value", name, t).Run([](ExecContext& c) { c.Set("value", c.Field("value")); });
        };
        constant("value", "Value", F, "数値 float number");
        constant("integer", "Integer", I, "整数 int");
        constant("boolean", "Boolean", B, "真偽 bool");
        constant("vector", "Vector", V, "ベクトル xyz");
        constant("color", "Color", C, "色 rgb");

        // ---- 数学
        std::vector<const char*> mathNames;
        for (const auto& m : kMath)
            mathNames.push_back(m.Name);
        NodeBuilder(list, "math", "Math", "Math", "数値の計算。0 で割ると 0 になります", "計算 add subtract multiply divide sine power 足す 引く 掛ける 割る")
            .Enum("operation", "演算", mathNames)
            .FloatIn("a", "A", 0.5f, -1e6f, 1e6f, kField).FloatIn("b", "B", 0.5f, -1e6f, 1e6f, kField).FloatIn("c", "C", 0, -1e6f, 1e6f, kField)
            .Flag("clamp", "結果を 0〜1 に収める", false)
            .Out("value", "Value", F, kField).Gpu()
            .Refine([](const Document&, const NodeData& n, NodeSockets& s) {
                const auto& op = kMath[std::clamp(static_cast<int>(n.Number("operation")), 0, int(std::size(kMath)) - 1)];
                if (op.Op == GEO_OP_SMOOTHSTEP)
                    s.Inputs[0].Name = "Min", s.Inputs[1].Name = "Max", s.Inputs[2].Name = "Value";
                s.Inputs.resize(op.Inputs);
            })
            .Run([](ExecContext& c) {
                const auto& op = kMath[std::clamp(c.Enum("operation"), 0, int(std::size(kMath)) - 1)];
                std::vector<FieldPtr> in{c.Field("a")};
                if (op.Inputs > 1) in.push_back(c.Field("b"));
                if (op.Inputs > 2) in.push_back(c.Field("c"));
                if (op.Name == std::string(kGreater))
                    std::swap(in[0], in[1]);
                FieldPtr r = Op(op.Op, F, in);
                c.Set("value", c.Flag("clamp") ? Op(GEO_OP_CLAMP, F, {r, K(0), K(1)}) : r);
            });
        NodeBuilder(list, "vector_math", "Vector Math", "Math", "ベクトルの計算", "ベクトル 内積 外積 長さ 正規化 dot cross length normalize distance rotate")
            .Enum("operation", "演算", kVectorNames)
            .VecIn("a", "A", {}, kField).VecIn("b", "B", {}, kField).FloatIn("scale", "Scale", 1, -1e6f, 1e6f, kField)
            .Out("vector", "Vector", V, kField).Out("value", "Value", F, kField).Gpu()
            .Refine([](const Document&, const NodeData& n, NodeSockets& s) {
                const auto op = static_cast<VectorOp>(static_cast<int>(n.Number("operation")));
                const bool unary = op == VectorOp::Length || op == VectorOp::Normalize || op == VectorOp::Absolute || op == VectorOp::Floor || op == VectorOp::Fraction || op == VectorOp::Sine;
                const bool scalar = op == VectorOp::Dot || op == VectorOp::Length || op == VectorOp::Distance;
                if (op == VectorOp::Rotate)
                    s.Inputs[1].Name = "Rotation", s.Inputs[1].Angle = true;
                if (op != VectorOp::Scale)
                    s.Inputs.erase(s.Inputs.begin() + 2);
                if (unary || op == VectorOp::Scale)
                    s.Inputs.erase(s.Inputs.begin() + 1);
                s.Outputs.erase(s.Outputs.begin() + (scalar ? 0 : 1));
            })
            .Run([](ExecContext& c) {
                const FieldPtr a = c.Field("a"), b = Fields::Convert(c.Field("b"), V);
                const auto dot = [](const FieldPtr& x, const FieldPtr& y) { return Op(GEO_OP_DOT, F, {x, y}); };
                FieldPtr v, s;
                switch (static_cast<VectorOp>(c.Enum("operation")))
                {
                    case VectorOp::Add: v = Op(GEO_OP_ADD, V, {a, b}); break;
                    case VectorOp::Subtract: v = Op(GEO_OP_SUB, V, {a, b}); break;
                    case VectorOp::Multiply: v = Op(GEO_OP_MUL, V, {a, b}); break;
                    case VectorOp::Divide: v = Op(GEO_OP_DIV, V, {a, b}); break;
                    case VectorOp::Cross: v = Op(GEO_OP_CROSS, V, {a, b}); break;
                    case VectorOp::Dot: s = dot(a, b); break;
                    case VectorOp::Length: s = Op(GEO_OP_LENGTH, F, {a}); break;
                    case VectorOp::Distance: s = Op(GEO_OP_LENGTH, F, {Op(GEO_OP_SUB, V, {a, b})}); break;
                    case VectorOp::Normalize: v = Op(GEO_OP_NORMALIZE, V, {a}); break;
                    case VectorOp::Scale: v = Op(GEO_OP_MUL, V, {a, Splat(c.Field("scale"))}); break;
                    case VectorOp::Absolute: v = Op(GEO_OP_ABS, V, {a}); break;
                    case VectorOp::Minimum: v = Op(GEO_OP_MIN, V, {a, b}); break;
                    case VectorOp::Maximum: v = Op(GEO_OP_MAX, V, {a, b}); break;
                    case VectorOp::Floor: v = Op(GEO_OP_FLOOR, V, {a}); break;
                    case VectorOp::Fraction: v = Op(GEO_OP_FRACT, V, {a}); break;
                    case VectorOp::Modulo: v = Op(GEO_OP_MOD, V, {a, b}); break;
                    case VectorOp::Sine: v = Op(GEO_OP_SIN, V, {a}); break;
                    case VectorOp::Rotate: v = Op(GEO_OP_ROTATE, V, {a, b}); break;
                    case VectorOp::Project: v = Op(GEO_OP_MUL, V, {b, Splat(Op(GEO_OP_DIV, F, {dot(a, b), dot(b, b)}))}); break;
                    default: {
                        const FieldPtr n = Op(GEO_OP_NORMALIZE, V, {b});
                        v = Op(GEO_OP_SUB, V, {a, Op(GEO_OP_MUL, V, {n, Splat(Op(GEO_OP_MUL, F, {dot(a, n), K(2)}))})});
                    }
                }
                if (v) c.Set("vector", v);
                if (s) c.Set("value", s);
            });
        NodeBuilder(list, "boolean_math", "Boolean Math", "Math", "条件の組み合わせ", "論理 and or not xor かつ または")
            .Enum("operation", "演算", {"And", "Or", "Not", "Xor"})
            .BoolIn("a", "A", false, kField).BoolIn("b", "B", false, kField).Out("value", "Value", B, kField).Gpu()
            .Refine([](const Document&, const NodeData& n, NodeSockets& s) { if (n.Number("operation") == 2) s.Inputs.pop_back(); })
            .Run([](ExecContext& c) {
                constexpr uint32_t ops[] = {GEO_OP_AND, GEO_OP_OR, GEO_OP_NOT, GEO_OP_XOR};
                const int op = std::clamp(c.Enum("operation"), 0, 3);
                c.Set("value", op == 2 ? Op(ops[2], B, {c.Field("a")}) : Op(ops[op], B, {c.Field("a"), c.Field("b")}));
            });
        NodeBuilder(list, "compare", "Compare", "Math", "2 つの値を比べます。Selection を作るときに使います", "比較 選択 selection greater less equal 以上 以下")
            .Enum("operation", "比較", {"Less Than", "Less or Equal", "Greater Than", "Greater or Equal", "Equal", "Not Equal"}, 2)
            .FloatIn("a", "A", 0, -1e6f, 1e6f, kField).FloatIn("b", "B", 0, -1e6f, 1e6f, kField).FloatIn("epsilon", "Epsilon", 0.001f, 0, 1000)
            .Out("result", "Result", B, kField).Gpu()
            .Refine([](const Document&, const NodeData& n, NodeSockets& s) { if (n.Number("operation") < 4) s.Inputs.pop_back(); })
            .Run([](ExecContext& c) {
                const FieldPtr a = c.Field("a"), b = c.Field("b");
                switch (c.Enum("operation"))
                {
                    case 0: return c.Set("result", Op(GEO_OP_LESS, B, {a, b}));
                    case 1: return c.Set("result", Op(GEO_OP_LESS_EQUAL, B, {a, b}));
                    case 2: return c.Set("result", Op(GEO_OP_LESS, B, {b, a}));
                    case 3: return c.Set("result", Op(GEO_OP_LESS_EQUAL, B, {b, a}));
                    default: {
                        const FieldPtr equal = Op(GEO_OP_EQUAL, B, {a, b}, {c.Float("epsilon")});
                        c.Set("result", c.Enum("operation") == 4 ? equal : Op(GEO_OP_NOT, B, {equal}));
                    }
                }
            });
        NodeBuilder(list, "map_range", "Map Range", "Math", "ある範囲の値を別の範囲へ写します", "範囲 remap normalize 変換")
            .Enum("mode", "補間", {"Linear", "Smoothstep"}).Flag("clamp", "範囲に収める", true)
            .FloatIn("value", "Value", 0, -1e6f, 1e6f, kField).FloatIn("from_min", "From Min", 0, -1e6f, 1e6f, kField).FloatIn("from_max", "From Max", 1, -1e6f, 1e6f, kField)
            .FloatIn("to_min", "To Min", 0, -1e6f, 1e6f, kField).FloatIn("to_max", "To Max", 1, -1e6f, 1e6f, kField)
            .Out("result", "Result", F, kField).Gpu()
            .Run([](ExecContext& c) {
                const FieldPtr v = c.Field("value"), lo = c.Field("from_min"), hi = c.Field("from_max");
                FieldPtr t;
                if (c.Enum("mode") == 1)
                    t = Op(GEO_OP_SMOOTHSTEP, F, {lo, hi, v});
                else
                {
                    t = Op(GEO_OP_DIV, F, {Op(GEO_OP_SUB, F, {v, lo}), Op(GEO_OP_SUB, F, {hi, lo})});
                    if (c.Flag("clamp"))
                        t = Op(GEO_OP_CLAMP, F, {t, K(0), K(1)});
                }
                c.Set("result", Op(GEO_OP_MIX, F, {c.Field("to_min"), c.Field("to_max"), t}));
            });
        NodeBuilder(list, "clamp", "Clamp", "Math", "値を範囲に収めます", "制限 limit")
            .FloatIn("value", "Value", 0, -1e6f, 1e6f, kField).FloatIn("min", "Min", 0, -1e6f, 1e6f, kField).FloatIn("max", "Max", 1, -1e6f, 1e6f, kField)
            .Out("result", "Result", F, kField).Gpu()
            .Run([](ExecContext& c) { c.Set("result", Op(GEO_OP_CLAMP, F, {c.Field("value"), c.Field("min"), c.Field("max")})); });
        NodeBuilder(list, "mix", "Mix", "Math", "2 つの値を割合で混ぜます", "混合 lerp blend interpolate")
            .Enum("type", "型", {"Float", "Vector", "Color"})
            .FloatIn("factor", "Factor", 0.5f, 0, 1, kField).FloatIn("a", "A", 0, -1e6f, 1e6f, kField).FloatIn("b", "B", 1, -1e6f, 1e6f, kField)
            .Out("result", "Result", F, kField).Gpu()
            .Refine([](const Document&, const NodeData& n, NodeSockets& s) {
                constexpr SocketType types[] = {F, V, C};
                s.Inputs[1].Type = s.Inputs[2].Type = s.Outputs[0].Type = types[std::clamp(static_cast<int>(n.Number("type")), 0, 2)];
            })
            .Run([](ExecContext& c) {
                const SocketType t = c.Sockets.Outputs[0].Type;
                c.Set("result", Op(GEO_OP_MIX, t, {c.Field("a"), c.Field("b"), Fields::Convert(c.Field("factor"), t)}));
            });
        NodeBuilder(list, "random_value", "Random Value", "Math", "要素ごとに決まった乱数。同じ ID と Seed なら常に同じ値です", "乱数 random seed ばらつき")
            .Enum("type", "型", {"Float", "Integer", "Vector", "Boolean"})
            .VecIn("min", "Min", {}, kField).VecIn("max", "Max", Float3(1.0f), kField).FloatIn("probability", "Probability", 0.5f, 0, 1, kField)
            .In("id", "ID", I, kField).Implicit("ID").IntIn("seed", "Seed", 0, 0, 100000)
            .Out("value", "Value", F, SocketUse::Source).Gpu()
            .Refine([](const Document&, const NodeData& n, NodeSockets& s) {
                constexpr SocketType types[] = {F, I, V, B};
                const int k = std::clamp(static_cast<int>(n.Number("type")), 0, 3);
                s.Inputs[0].Type = s.Inputs[1].Type = s.Outputs[0].Type = types[k];
                if (k == 3)
                    s.Inputs.erase(s.Inputs.begin(), s.Inputs.begin() + 2);
                else
                    s.Inputs.erase(s.Inputs.begin() + 2);
            })
            .Run([](ExecContext& c) {
                const FieldPtr random = Op(GEO_OP_RANDOM, V, {c.Field("id"), c.Field("seed")});
                const FieldPtr x = Op(GEO_OP_COMPONENT, F, {random}, {0});
                switch (c.Enum("type"))
                {
                    case 1: {
                        const FieldPtr lo = Fields::Convert(c.Field("min"), F), hi = Fields::Convert(c.Field("max"), F);
                        const FieldPtr span = Op(GEO_OP_ADD, F, {Op(GEO_OP_SUB, F, {hi, lo}), K(1)});
                        const FieldPtr r = Op(GEO_OP_ADD, F, {lo, Op(GEO_OP_FLOOR, F, {Op(GEO_OP_MUL, F, {x, span})})});
                        return c.Set("value", Op(GEO_OP_MIN, I, {r, hi}));
                    }
                    case 2: return c.Set("value", Op(GEO_OP_MIX, V, {c.Field("min"), c.Field("max"), random}));
                    case 3: return c.Set("value", Op(GEO_OP_LESS, B, {x, c.Field("probability")}));
                    default: return c.Set("value", Op(GEO_OP_MIX, F, {c.Field("min"), c.Field("max"), x}));
                }
            });
        NodeBuilder(list, "float_curve", "Float Curve", "Math", "カーブで値を変換します（入力は 0〜1）", "カーブ 曲線 profile")
            .FloatIn("value", "Value", 1, 0, 1, kField).FloatIn("factor", "Factor", 1, 0, 1, kField)
            .Prop([] {
                PropertyDecl p;
                p.Id = "curve", p.Name = "カーブ", p.What = PropertyDecl::Kind::Curve, p.Default.Points = {0, 0, 1, 1};
                return p;
            }())
            .Out("value", "Value", F, kField).Gpu()
            .Run([](ExecContext& c) {
                const FieldPtr v = c.Field("value"), y = Fields::Op(GEO_OP_RAMP, F, {v}, {}, MakeCurve(c.Property("curve").Points));
                c.Set("value", Op(GEO_OP_MIX, F, {v, y, c.Field("factor")}));
            });
        NodeBuilder(list, "color_ramp", "Color Ramp", "Math", "値を色のグラデーションに置き換えます", "グラデーション gradient カラーランプ")
            .FloatIn("factor", "Factor", 0.5f, 0, 1, kField)
            .Enum("mode", "補間", {"Linear", "Constant", "Ease"})
            .Prop([] {
                PropertyDecl p;
                p.Id = "ramp", p.Name = "カラーランプ", p.What = PropertyDecl::Kind::Ramp, p.Default.Points = {0, 0, 0, 0, 1, 1, 1, 1, 1, 1};
                return p;
            }())
            .Out("color", "Color", C, kField).Gpu()
            .Run([](ExecContext& c) { c.Set("color", Fields::Op(GEO_OP_RAMP, C, {c.Field("factor")}, {}, MakeRamp(c.Property("ramp").Points, c.Enum("mode")))); });
        NodeBuilder(list, "separate_xyz", "Separate XYZ", "Math", "ベクトルを成分に分けます", "分解 成分 split height")
            .VecIn("vector", "Vector", {}, kField)
            .Out("x", "X", F, kField).Out("y", "Y", F, kField).Out("z", "Z", F, kField).Gpu()
            .Run([](ExecContext& c) {
                const char* const names[] = {"x", "y", "z"};
                for (int i = 0; i < 3; ++i)
                    c.Set(names[i], Op(GEO_OP_COMPONENT, F, {c.Field("vector")}, {float(i)}));
            });
        NodeBuilder(list, "combine_xyz", "Combine XYZ", "Math", "成分からベクトルを作ります", "合成 成分 make vector")
            .FloatIn("x", "X", 0, -1e6f, 1e6f, kField).FloatIn("y", "Y", 0, -1e6f, 1e6f, kField).FloatIn("z", "Z", 0, -1e6f, 1e6f, kField)
            .Out("vector", "Vector", V, kField).Gpu()
            .Run([](ExecContext& c) { c.Set("vector", Op(GEO_OP_COMBINE, V, {c.Field("x"), c.Field("y"), c.Field("z")})); });
        NodeBuilder(list, "align_rotation", "Align Rotation to Vector", "Math", "Y 軸を指定した向きに合わせる回転を作ります。法線に沿って物を立てるときに使います", "回転 向き normal rotation euler")
            .VecIn("vector", "Vector", {0, 1, 0}, kField).FloatIn("factor", "Factor", 1, 0, 1, kField).FloatIn("spin", "Spin", 0, -360, 360, kField).AsAngle()
            .Out("rotation", "Rotation", V, kField)
            .Run([](ExecContext& c) {
                struct Align final : FieldBarrier
                {
                    GArray Evaluate(const FieldContext&, const std::vector<GArray>& in) const override
                    {
                        const auto& v = std::get<std::vector<Float3>>(in[0]);
                        const auto &f = std::get<std::vector<float>>(in[1]), &s = std::get<std::vector<float>>(in[2]);
                        std::vector<Float3> out(v.size());
                        for (size_t i = 0; i < v.size(); ++i)
                        {
                            const Float3 up = Normalize(Lerp(Float3{0, 1, 0}, Normalize(v[i]), f[i]), {0, 1, 0});
                            out[i] = EulerFromMatrix(Matrix::Rotate({0, s[i], 0}) * Matrix::Rotate(AlignYToVector(up)));
                        }
                        return out;
                    }
                };
                const std::vector<FieldPtr> in{c.Field("vector"), c.Field("factor"), c.Field("spin")};
                if (std::all_of(in.begin(), in.end(), [](const FieldPtr& f) { return f->IsConstant(); }))
                {
                    const auto one = [](const Float4& v) { return std::vector<Float3>{{v.x, v.y, v.z}}; };
                    const std::vector<Float3> origin(1);
                    const GArray r = Align{}.Evaluate(FieldContext::On(origin), {one(in[0]->Value), std::vector<float>{in[1]->Value.x}, std::vector<float>{in[2]->Value.x}});
                    return c.Set("rotation", Fields::Constant(std::get<std::vector<Float3>>(r)[0]));
                }
                c.Set("rotation", Fields::Barrier(V, in, std::make_shared<Align>(), 0x616c6967));
            });

        // ---- ノイズ（Procedural Studio の基底を共有）
        using ProcStudio::Basis;
        using ProcStudio::FractalType;
        const auto basis = [&](const char* type, const char* name, const char* description, const char* keywords, Basis b) {
            NoiseNode(list, type, name, description, keywords, true)
                .Out("value", "Value", F, kField)
                .Run([b](ExecContext& c) {
                    c.Set("value", Noise(ScaledPosition(c), b, FractalType::FBm, c.Int("detail"), c.Int("seed"), c.Float("lacunarity"), c.Float("roughness")));
                });
        };
        basis("perlin_noise", "Perlin Noise", "なめらかな起伏。値は 0.5 を中心に振れます", "パーリン ノイズ texture", Basis::Perlin);
        basis("simplex_noise", "Simplex Noise", "方向の偏りが少ないノイズ", "シンプレックス ノイズ", Basis::Simplex);
        basis("gradient_noise", "Gradient Noise", "値ノイズと勾配ノイズを合わせた、柔らかい起伏", "勾配 ノイズ value", Basis::ValueGradient);
        NoiseNode(list, "worley_noise", "Worley Noise", "最も近い点までの距離。石畳や細胞の模様になります", "ウォーリー セル cellular", false)
            .Out("distance", "Distance", F, kField).Out("edge", "Edge", F, kField)
            .Run([](ExecContext& c) {
                const FieldPtr p = ScaledPosition(c);
                // 基底の出力は saturate(距離 × 1.2)。元の距離へ戻す
                c.Set("distance", Op(GEO_OP_DIV, F, {Noise(p, Basis::Worley, FractalType::None, 1, c.Int("seed"), 2, 0.5f), K(1.2f)}));
                c.Set("edge", Noise(p, Basis::CellEdge, FractalType::None, 1, c.Int("seed"), 2, 0.5f));
            });
        NoiseNode(list, "voronoi", "Voronoi", "空間をセルに分け、セルごとの乱数と距離を返します", "ボロノイ セル cell", false)
            .Out("cell", "Cell Value", F, kField).Out("distance", "Distance", F, kField)
            .Run([](ExecContext& c) {
                const FieldPtr p = ScaledPosition(c);
                c.Set("cell", Noise(p, Basis::Voronoi, FractalType::None, 1, c.Int("seed"), 2, 0.5f));
                c.Set("distance", Op(GEO_OP_DIV, F, {Noise(p, Basis::Worley, FractalType::None, 1, c.Int("seed"), 2, 0.5f), K(1.2f)}));
            });
        NoiseNode(list, "fbm", "FBM", "ノイズを何段も重ねた自然な起伏", "フラクタル fractal 地形 fbm", true)
            .Enum("basis", "基底", {"Perlin", "Simplex", "Value", "Worley"})
            .Enum("fractal", "重ね方", {"FBM", "Billow", "Turbulence", "Hybrid Multifractal"})
            .Out("value", "Value", F, kField)
            .Run([](ExecContext& c) {
                constexpr Basis bases[] = {Basis::Perlin, Basis::Simplex, Basis::Value, Basis::Worley};
                constexpr FractalType fractals[] = {FractalType::FBm, FractalType::Billow, FractalType::Turbulence, FractalType::HybridMultifractal};
                c.Set("value", Noise(ScaledPosition(c), bases[std::clamp(c.Enum("basis"), 0, 3)], fractals[std::clamp(c.Enum("fractal"), 0, 3)], c.Int("detail"), c.Int("seed"), c.Float("lacunarity"), c.Float("roughness")));
            });
        NoiseNode(list, "ridged_noise", "Ridged Noise", "尾根の立った山脈のような起伏", "リッジ 尾根 山 mountain", true)
            .FloatIn("offset", "Offset", 1, 0.5f, 2)
            .Out("value", "Value", F, kField)
            .Run([](ExecContext& c) {
                c.Set("value", Noise(ScaledPosition(c), Basis::Perlin, FractalType::Ridged, c.Int("detail"), c.Int("seed"), c.Float("lacunarity"), c.Float("roughness"), c.Float("offset")));
            });
        NoiseNode(list, "domain_warp", "Domain Warp", "座標をノイズでゆがめます。Vector を別のノイズにつなぐと、流れるような形になります", "ドメインワープ ゆがみ distort", true)
            .FloatIn("strength", "Strength", 0.5f, -100, 100, kField)
            .Out("vector", "Vector", V, kField).Out("value", "Value", F, kField)
            .Run([](ExecContext& c) {
                const FieldPtr p = ScaledPosition(c);
                const int detail = c.Int("detail"), seed = c.Int("seed");
                const float lacunarity = c.Float("lacunarity"), gain = c.Float("roughness");
                FieldPtr axis[3];
                for (int i = 0; i < 3; ++i)
                {
                    const FieldPtr n = Noise(p, Basis::Perlin, FractalType::FBm, detail, seed + 101 * (i + 1), lacunarity, gain);
                    axis[i] = Op(GEO_OP_MULADD, F, {n, K(2), K(-1)});
                }
                const FieldPtr offset = Op(GEO_OP_MUL, V, {Op(GEO_OP_COMBINE, V, {axis[0], axis[1], axis[2]}), Splat(c.Field("strength"))});
                const FieldPtr warped = Op(GEO_OP_ADD, V, {c.Field("vector"), offset});
                c.Set("vector", warped);
                c.Set("value", Noise(Op(GEO_OP_MUL, V, {warped, Splat(c.Field("scale"))}), Basis::Perlin, FractalType::FBm, detail, seed, lacunarity, gain));
            });
        NoiseNode(list, "curl_noise", "Curl Noise", "発散の無い流れの向き。煙や粒子の動きに使います", "カール 流れ flow velocity", false)
            .Out("vector", "Vector", V, kField)
            .Run([](ExecContext& c) { c.Set("vector", Op(GEO_OP_CURL, V, {ScaledPosition(c)}, {0, 0, 0, float(c.Int("seed") & 0xffffff)})); });
        (void)KV;
    }
}
