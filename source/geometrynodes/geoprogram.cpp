#include "geoprogram.h"
#include "geoparallel.h"
#include "../procedural/noisebatch.h"

namespace GeoNodes
{
    namespace
    {
        constexpr size_t kBatch = 256;
        constexpr float kInt24 = 16777215.0f;

        struct Register
        {
            float L[4][kBatch];
        };

        template <typename F> void Unary(Register& d, const Register& a, uint32_t lanes, size_t n, F f)
        {
            for (uint32_t l = 0; l < lanes; ++l)
                for (size_t i = 0; i < n; ++i)
                    d.L[l][i] = f(a.L[l][i]);
        }
        template <typename F> void Binary(Register& d, const Register& a, const Register& b, uint32_t lanes, size_t n, F f)
        {
            for (uint32_t l = 0; l < lanes; ++l)
                for (size_t i = 0; i < n; ++i)
                    d.L[l][i] = f(a.L[l][i], b.L[l][i]);
        }
        template <typename F>
        void Ternary(Register& d, const Register& a, const Register& b, const Register& c, uint32_t lanes, size_t n, F f)
        {
            for (uint32_t l = 0; l < lanes; ++l)
                for (size_t i = 0; i < n; ++i)
                    d.L[l][i] = f(a.L[l][i], b.L[l][i], c.L[l][i]);
        }

        uint32_t ToKey(float v) // 負の値も区別できる整数キー
        {
            return static_cast<uint32_t>(static_cast<int32_t>(std::clamp(std::floor(v + 0.5f), -kInt24, kInt24)));
        }

        void FractalSum(const Instruction& in, const Register& p, float* out, size_t n)
        {
            // 基底は Procedural Studio と共通（source/procedural）。クランプ前の値を使い、山頂が平らになるのを防ぐ
            ProcStudio::NoiseParams s;
            s.BasisType = static_cast<ProcStudio::Basis>(static_cast<int>(in.P[0]));
            s.Fractal = static_cast<ProcStudio::FractalType>(static_cast<int>(in.P[1]));
            s.Octaves = static_cast<int>(in.P[2]);
            s.Seed = static_cast<uint32_t>(in.P[3]);
            s.Frequency = 1;
            s.Lacunarity = in.P[4];
            s.Gain = in.P[5];
            s.RidgeOffset = in.P[6];
            ProcStudio::FractalNoiseBatch(s, p.L[0], p.L[1], p.L[2], out, n);
        }

        // 3 つの Perlin ノイズを成分とするポテンシャルの回転（中心差分）
        void Curl(const Register& p, Register& d, uint32_t seed, size_t n)
        {
            const float h = 0.01f;
            float shifted[kBatch], plus[kBatch], minus[kBatch];
            for (int axis = 0; axis < 3; ++axis)
                std::fill_n(d.L[axis], n, 0.0f);
            // 成分 out に、ポテンシャル potential の along 方向の傾きを sign 倍して足す
            const auto add = [&](int out, uint32_t potential, int along, float sign) {
                const float* c[3] = {p.L[0], p.L[1], p.L[2]};
                c[along] = shifted;
                for (size_t i = 0; i < n; ++i)
                    shifted[i] = p.L[along][i] + h;
                ProcStudio::PerlinBatch(c[0], c[1], c[2], HashU32(seed, potential), plus, n);
                for (size_t i = 0; i < n; ++i)
                    shifted[i] = p.L[along][i] - h;
                ProcStudio::PerlinBatch(c[0], c[1], c[2], HashU32(seed, potential), minus, n);
                for (size_t i = 0; i < n; ++i)
                    d.L[out][i] += sign * ((plus[i] - minus[i]) / (2 * h));
            };
            add(0, 2, 1, 1), add(0, 1, 2, -1);
            add(1, 0, 2, 1), add(1, 2, 0, -1);
            add(2, 1, 0, 1), add(2, 0, 1, -1);
        }

        float SmoothMin(float a, float b, float k)
        {
            if (k <= 0)
                return (std::min)(a, b);
            const float h = (std::max)(k - std::fabs(a - b), 0.0f) / k;
            return (std::min)(a, b) - h * h * k * 0.25f;
        }
        float RepeatAxis(float v, float spacing, float count)
        {
            if (spacing <= 0)
                return v;
            float cell = std::floor(v / spacing + 0.5f);
            if (count >= 0)
                cell = std::clamp(cell, -count, count);
            return v - spacing * cell;
        }

        void Execute(const Program& program, const Program::Inputs& inputs, size_t begin, size_t n, Register* r)
        {
            for (const Instruction& in : program.Code)
            {
                Register& d = r[in.Dst];
                const Register &a = r[in.A], &b = r[in.B], &c = r[in.C];
                const uint32_t lanes = in.Lanes;
                const auto vec = [&](const Register& v, size_t i) { return Float3{v.L[0][i], v.L[1][i], v.L[2][i]}; };
                const auto set = [&](size_t i, const Float3& v) { d.L[0][i] = v.x, d.L[1][i] = v.y, d.L[2][i] = v.z; };
                switch (in.Op)
                {
                    case GEO_OP_CONST:
                        for (uint32_t l = 0; l < lanes; ++l)
                            std::fill_n(d.L[l], n, in.P[l]);
                        break;
                    case GEO_OP_POSITION:
                    case GEO_OP_NORMAL: {
                        const Float3* source = in.Op == GEO_OP_POSITION ? inputs.Positions : inputs.Normals;
                        for (size_t i = 0; i < n; ++i)
                            set(i, source ? source[begin + i] : Float3{});
                        break;
                    }
                    case GEO_OP_INDEX:
                        for (size_t i = 0; i < n; ++i)
                            d.L[0][i] = static_cast<float>(inputs.FirstIndex + begin + i);
                        break;
                    case GEO_OP_INPUT:
                        std::visit(
                            [&](const auto& v) {
                                using T = std::decay_t<decltype(v[0])>;
                                for (size_t i = 0; i < n; ++i)
                                    if constexpr (std::is_same_v<T, Float3>)
                                        set(i, v[begin + i]);
                                    else if constexpr (std::is_same_v<T, Float4>)
                                        set(i, {v[begin + i].x, v[begin + i].y, v[begin + i].z}), d.L[3][i] = v[begin + i].w;
                                    else
                                        d.L[0][i] = static_cast<float>(v[begin + i]);
                            },
                            (*inputs.Arrays)[in.Table]);
                        break;
                    case GEO_OP_ADD: Binary(d, a, b, lanes, n, [](float x, float y) { return x + y; }); break;
                    case GEO_OP_SUB: Binary(d, a, b, lanes, n, [](float x, float y) { return x - y; }); break;
                    case GEO_OP_MUL: Binary(d, a, b, lanes, n, [](float x, float y) { return x * y; }); break;
                    case GEO_OP_DIV: Binary(d, a, b, lanes, n, [](float x, float y) { return y != 0 ? x / y : 0; }); break;
                    case GEO_OP_MIN: Binary(d, a, b, lanes, n, [](float x, float y) { return y < x ? y : x; }); break;
                    case GEO_OP_MAX: Binary(d, a, b, lanes, n, [](float x, float y) { return y > x ? y : x; }); break;
                    case GEO_OP_POW:
                        Binary(d, a, b, lanes, n, [](float x, float y) {
                            // 負の底は整数乗だけを定義する（NaN を形状へ流さない）
                            if (x < 0)
                            {
                                const float k = std::floor(y + 0.5f);
                                if (k != y)
                                    return 0.0f;
                                const float v = std::pow(-x, y);
                                return std::fmod(std::fabs(k), 2.0f) == 1.0f ? -v : v;
                            }
                            return x == 0 ? (y == 0 ? 1.0f : 0.0f) : std::pow(x, y);
                        });
                        break;
                    case GEO_OP_MOD: Binary(d, a, b, lanes, n, [](float x, float y) { return y != 0 ? x - y * std::floor(x / y) : 0; }); break;
                    case GEO_OP_ATAN2: Binary(d, a, b, lanes, n, [](float y, float x) { return x == 0 && y == 0 ? 0 : std::atan2(y, x); }); break;
                    case GEO_OP_MULADD: Ternary(d, a, b, c, lanes, n, [](float x, float y, float z) { return x * y + z; }); break;
                    case GEO_OP_ABS: Unary(d, a, lanes, n, [](float x) { return std::fabs(x); }); break;
                    case GEO_OP_FLOOR: Unary(d, a, lanes, n, [](float x) { return std::floor(x); }); break;
                    case GEO_OP_CEIL: Unary(d, a, lanes, n, [](float x) { return std::ceil(x); }); break;
                    case GEO_OP_FRACT: Unary(d, a, lanes, n, [](float x) { return x - std::floor(x); }); break;
                    case GEO_OP_SQRT: Unary(d, a, lanes, n, [](float x) { return x > 0 ? std::sqrt(x) : 0; }); break;
                    case GEO_OP_SIN: Unary(d, a, lanes, n, [](float x) { return std::sin(x); }); break;
                    case GEO_OP_COS: Unary(d, a, lanes, n, [](float x) { return std::cos(x); }); break;
                    case GEO_OP_TAN: Unary(d, a, lanes, n, [](float x) { return std::tan(x); }); break;
                    case GEO_OP_EXP: Unary(d, a, lanes, n, [](float x) { return std::exp(x < 80 ? x : 80); }); break;
                    case GEO_OP_LOG: Unary(d, a, lanes, n, [](float x) { return x > 0 ? std::log(x) : 0; }); break;
                    case GEO_OP_SIGN: Unary(d, a, lanes, n, [](float x) { return x > 0 ? 1.0f : (x < 0 ? -1.0f : 0.0f); }); break;
                    case GEO_OP_ROUND: Unary(d, a, lanes, n, [](float x) { return std::floor(x + 0.5f); }); break;
                    case GEO_OP_ASIN: Unary(d, a, lanes, n, [](float x) { return std::asin(std::clamp(x, -1.0f, 1.0f)); }); break;
                    case GEO_OP_ACOS: Unary(d, a, lanes, n, [](float x) { return std::acos(std::clamp(x, -1.0f, 1.0f)); }); break;
                    case GEO_OP_CLAMP: Ternary(d, a, b, c, lanes, n, [](float x, float lo, float hi) { return (std::min)((std::max)(x, lo), hi); }); break;
                    case GEO_OP_MIX: Ternary(d, a, b, c, lanes, n, [](float x, float y, float t) { return x + (y - x) * t; }); break;
                    case GEO_OP_SMOOTHSTEP:
                        Ternary(d, a, b, c, lanes, n, [](float lo, float hi, float x) {
                            const float t = hi != lo ? std::clamp((x - lo) / (hi - lo), 0.0f, 1.0f) : (x >= hi ? 1.0f : 0.0f);
                            return t * t * (3 - 2 * t);
                        });
                        break;
                    case GEO_OP_LESS: Binary(d, a, b, lanes, n, [](float x, float y) { return x < y ? 1.0f : 0.0f; }); break;
                    case GEO_OP_LESS_EQUAL: Binary(d, a, b, lanes, n, [](float x, float y) { return x <= y ? 1.0f : 0.0f; }); break;
                    case GEO_OP_EQUAL: {
                        const float e = in.P[0];
                        Binary(d, a, b, lanes, n, [e](float x, float y) { return std::fabs(x - y) <= e ? 1.0f : 0.0f; });
                        break;
                    }
                    case GEO_OP_AND: Binary(d, a, b, lanes, n, [](float x, float y) { return x > 0 && y > 0 ? 1.0f : 0.0f; }); break;
                    case GEO_OP_OR: Binary(d, a, b, lanes, n, [](float x, float y) { return x > 0 || y > 0 ? 1.0f : 0.0f; }); break;
                    case GEO_OP_XOR: Binary(d, a, b, lanes, n, [](float x, float y) { return (x > 0) != (y > 0) ? 1.0f : 0.0f; }); break;
                    case GEO_OP_NOT: Unary(d, a, lanes, n, [](float x) { return x > 0 ? 0.0f : 1.0f; }); break;
                    case GEO_OP_SELECT:
                        for (uint32_t l = 0; l < lanes; ++l)
                            for (size_t i = 0; i < n; ++i)
                                d.L[l][i] = c.L[0][i] > 0 ? b.L[l][i] : a.L[l][i];
                        break;
                    case GEO_OP_DOT:
                        for (size_t i = 0; i < n; ++i)
                            d.L[0][i] = Dot(vec(a, i), vec(b, i));
                        break;
                    case GEO_OP_CROSS:
                        for (size_t i = 0; i < n; ++i)
                            set(i, Cross(vec(a, i), vec(b, i)));
                        break;
                    case GEO_OP_LENGTH:
                        for (size_t i = 0; i < n; ++i)
                            d.L[0][i] = Length(vec(a, i));
                        break;
                    case GEO_OP_NORMALIZE:
                        for (size_t i = 0; i < n; ++i)
                            set(i, Normalize(vec(a, i), {0, 0, 0}));
                        break;
                    case GEO_OP_SPLAT:
                        for (uint32_t l = lanes; l-- > 0;) // 割り当て側が a と d を必ず別のレジスターにする
                            if (l == 3)
                                std::fill_n(d.L[3], n, 1.0f);
                            else
                                std::memcpy(d.L[l], a.L[0], n * sizeof(float));
                        break;
                    case GEO_OP_COMPONENT:
                        std::memmove(d.L[0], a.L[static_cast<int>(in.P[0])], n * sizeof(float));
                        break;
                    case GEO_OP_COMBINE:
                        for (size_t i = 0; i < n; ++i)
                            set(i, {a.L[0][i], b.L[0][i], c.L[0][i]});
                        break;
                    case GEO_OP_AVERAGE:
                        for (size_t i = 0; i < n; ++i)
                            d.L[0][i] = (a.L[0][i] + a.L[1][i] + a.L[2][i]) / 3.0f;
                        break;
                    case GEO_OP_LUMINANCE:
                        for (size_t i = 0; i < n; ++i)
                            d.L[0][i] = a.L[0][i] * 0.2126f + a.L[1][i] * 0.7152f + a.L[2][i] * 0.0722f;
                        break;
                    case GEO_OP_ROTATE:
                        for (size_t i = 0; i < n; ++i)
                            set(i, Matrix::Rotate(vec(b, i)).Vector(vec(a, i)));
                        break;
                    case GEO_OP_TO_BOOL: Unary(d, a, 1, n, [](float x) { return x > 0 ? 1.0f : 0.0f; }); break;
                    case GEO_OP_ANY:
                        for (size_t i = 0; i < n; ++i)
                            d.L[0][i] = a.L[0][i] != 0 || a.L[1][i] != 0 || a.L[2][i] != 0 ? 1.0f : 0.0f;
                        break;
                    case GEO_OP_OPAQUE:
                        for (size_t i = 0; i < n; ++i)
                            set(i, vec(a, i)), d.L[3][i] = 1;
                        break;
                    case GEO_OP_NOISE: FractalSum(in, a, d.L[0], n); break;
                    case GEO_OP_CURL: Curl(a, d, static_cast<uint32_t>(in.P[3]), n); break;
                    case GEO_OP_RANDOM:
                        for (size_t i = 0; i < n; ++i)
                        {
                            uint32_t h = HashU32(ToKey(a.L[0][i]), ToKey(b.L[0][i]));
                            for (uint32_t l = 0; l < 4; ++l)
                            {
                                h = HashU32(h + 0x9e3779b9u);
                                d.L[l][i] = Unit(h);
                            }
                        }
                        break;
                    case GEO_OP_RAMP: {
                        const auto& table = *program.Ramps[in.Table];
                        for (size_t i = 0; i < n; ++i)
                        {
                            const float t = std::clamp(a.L[0][i], 0.0f, 1.0f) * float(GEO_LUT_SIZE - 1);
                            const int k = (std::min)(static_cast<int>(t), static_cast<int>(GEO_LUT_SIZE) - 2);
                            const float f = t - static_cast<float>(k);
                            const Float4 v = table[k] * (1 - f) + table[k + 1] * f;
                            d.L[0][i] = v.x;
                            if (lanes > 1)
                                d.L[1][i] = v.y, d.L[2][i] = v.z;
                            if (lanes > 3)
                                d.L[3][i] = v.w;
                        }
                        break;
                    }
                    case GEO_OP_SD_SPHERE:
                        for (size_t i = 0; i < n; ++i)
                            d.L[0][i] = Length(vec(a, i)) - in.P[0];
                        break;
                    case GEO_OP_SD_BOX:
                        for (size_t i = 0; i < n; ++i)
                        {
                            const float qx = std::fabs(a.L[0][i]) - in.P[0] + in.P[3], qy = std::fabs(a.L[1][i]) - in.P[1] + in.P[3],
                                        qz = std::fabs(a.L[2][i]) - in.P[2] + in.P[3];
                            const Float3 o{(std::max)(qx, 0.0f), (std::max)(qy, 0.0f), (std::max)(qz, 0.0f)};
                            d.L[0][i] = Length(o) + (std::min)((std::max)(qx, (std::max)(qy, qz)), 0.0f) - in.P[3];
                        }
                        break;
                    case GEO_OP_SD_CAPSULE:
                        for (size_t i = 0; i < n; ++i)
                        {
                            const Float3 p = vec(a, i);
                            d.L[0][i] = Length({p.x, p.y - std::clamp(p.y, -in.P[0], in.P[0]), p.z}) - in.P[1];
                        }
                        break;
                    case GEO_OP_SD_TORUS:
                        for (size_t i = 0; i < n; ++i)
                        {
                            const Float3 p = vec(a, i);
                            const float q = std::sqrt(p.x * p.x + p.z * p.z) - in.P[0];
                            d.L[0][i] = std::sqrt(q * q + p.y * p.y) - in.P[1];
                        }
                        break;
                    case GEO_OP_SD_CYLINDER:
                        for (size_t i = 0; i < n; ++i)
                        {
                            const Float3 p = vec(a, i);
                            const float dx = std::sqrt(p.x * p.x + p.z * p.z) - in.P[0], dy = std::fabs(p.y) - in.P[1];
                            const float ox = (std::max)(dx, 0.0f), oy = (std::max)(dy, 0.0f);
                            d.L[0][i] = std::sqrt(ox * ox + oy * oy) + (std::min)((std::max)(dx, dy), 0.0f);
                        }
                        break;
                    case GEO_OP_SD_PLANE:
                        for (size_t i = 0; i < n; ++i)
                            d.L[0][i] = Dot(vec(a, i), {in.P[0], in.P[1], in.P[2]}) - in.P[3];
                        break;
                    case GEO_OP_SD_UNION: {
                        const float k = in.P[0];
                        Binary(d, a, b, 1, n, [k](float x, float y) { return SmoothMin(x, y, k); });
                        break;
                    }
                    case GEO_OP_SD_INTERSECT: {
                        const float k = in.P[0];
                        Binary(d, a, b, 1, n, [k](float x, float y) { return -SmoothMin(-x, -y, k); });
                        break;
                    }
                    case GEO_OP_SD_SUBTRACT: {
                        const float k = in.P[0];
                        Binary(d, a, b, 1, n, [k](float x, float y) { return -SmoothMin(-x, y, k); });
                        break;
                    }
                    case GEO_OP_SD_GRID: {
                        const Volume& grid = *program.Grids[in.Table];
                        for (size_t i = 0; i < n; ++i)
                        {
                            // 格子の外では、最も近い格子内の値に外側の距離を足す（下界として安全側）
                            const Bounds box = grid.Box();
                            const Float3 p = vec(a, i), q = Min(Max(p, box.Lo), box.Hi);
                            d.L[0][i] = grid.Sample(q) + Length(p - q);
                        }
                        break;
                    }
                    case GEO_OP_P_REPEAT:
                        for (size_t i = 0; i < n; ++i)
                            set(i, {RepeatAxis(a.L[0][i], in.P[0], in.P[3]), RepeatAxis(a.L[1][i], in.P[1], in.P[4]),
                                    RepeatAxis(a.L[2][i], in.P[2], in.P[5])});
                        break;
                    case GEO_OP_P_TWIST:
                        for (size_t i = 0; i < n; ++i)
                        {
                            const Float3 p = vec(a, i);
                            const float co = std::cos(in.P[0] * p.y), si = std::sin(in.P[0] * p.y);
                            set(i, {co * p.x - si * p.z, p.y, si * p.x + co * p.z});
                        }
                        break;
                    case GEO_OP_P_BEND:
                        for (size_t i = 0; i < n; ++i)
                        {
                            const Float3 p = vec(a, i);
                            const float co = std::cos(in.P[0] * p.x), si = std::sin(in.P[0] * p.x);
                            set(i, {co * p.x - si * p.y, si * p.x + co * p.y, p.z});
                        }
                        break;
                    case GEO_OP_P_AFFINE:
                        for (size_t i = 0; i < n; ++i)
                        {
                            const Float3 p = vec(a, i);
                            set(i, {p.x * in.P[0] + p.y * in.P[3] + p.z * in.P[6] + in.P[9],
                                    p.x * in.P[1] + p.y * in.P[4] + p.z * in.P[7] + in.P[10],
                                    p.x * in.P[2] + p.y * in.P[5] + p.z * in.P[8] + in.P[11]});
                        }
                        break;
                    default:
                        for (uint32_t l = 0; l < lanes; ++l)
                            std::fill_n(d.L[l], n, 0.0f);
                        break;
                }
            }
        }
    }

    void Program::Run(size_t count, const Inputs& inputs, const Sink& sink, bool parallel) const
    {
        const auto work = [&](size_t begin, size_t end) {
            // 1 スレッドで使い回す作業領域（レジスター 1 本が 4KB）
            thread_local std::vector<Register> registers;
            if (registers.size() < Registers + 1)
                registers.resize(Registers + 1);
            for (size_t b = begin; b < end; b += kBatch)
            {
                const size_t n = (std::min)(kBatch, end - b);
                Execute(*this, inputs, b, n, registers.data());
                for (size_t o = 0; o < Outputs.size(); ++o)
                {
                    const Register& r = registers[Outputs[o]];
                    const float* const lanes[4] = {r.L[0], r.L[1], r.L[2], r.L[3]};
                    sink(o, b, n, lanes);
                }
            }
        };
        if (parallel)
            ParallelFor(count, kBatch * 8, work);
        else
            work(0, count);
    }

    void Program::RunScalar(const Float3* positions, size_t count, float* out, bool parallel) const
    {
        Inputs inputs;
        inputs.Positions = positions;
        Run(count, inputs,
            [&](size_t, size_t begin, size_t n, const float* const lanes[4]) {
                std::memcpy(out + begin, lanes[0], n * sizeof(float));
            },
            parallel);
    }

    // ============================================================ ProgramBuilder
    ProgramBuilder::Value ProgramBuilder::Emit(uint32_t op, uint32_t lanes, Value a, Value b, Value c,
                                               std::initializer_list<float> parameters, uint32_t table)
    {
        Instruction in;
        in.Op = op, in.Lanes = lanes, in.A = a, in.B = b, in.C = c, in.Table = table;
        size_t k = 0;
        for (float p : parameters)
            in.P[k++] = p;
        // 同じ計算は 1 回だけ行う（Dst と Pad はまだ 0）
        Hasher h;
        h.Bytes(&in, sizeof(in));
        for (const auto& [hash, value] : m_Lookup)
            if (hash == h.Value && std::memcmp(&m_Program.Code[value], &in, sizeof(in)) == 0)
                return value;
        m_Program.Code.push_back(in);
        const Value value = static_cast<Value>(m_Program.Code.size() - 1);
        m_Lookup.emplace_back(h.Value, value);
        return value;
    }
    ProgramBuilder::Value ProgramBuilder::Constant(const Float4& v, uint32_t lanes)
    {
        return Emit(GEO_OP_CONST, lanes, kNone, kNone, kNone, {v.x, v.y, v.z, v.w});
    }
    ProgramBuilder::Value ProgramBuilder::Position()
    {
        if (m_Position == kNone)
            m_Position = Emit(GEO_OP_POSITION, 3);
        return m_Position;
    }
    uint32_t ProgramBuilder::AddRamp(const RampTable& ramp)
    {
        for (size_t i = 0; i < m_Program.Ramps.size(); ++i)
            if (m_Program.Ramps[i] == ramp)
                return static_cast<uint32_t>(i);
        m_Program.Ramps.push_back(ramp);
        return static_cast<uint32_t>(m_Program.Ramps.size() - 1);
    }
    uint32_t ProgramBuilder::AddGrid(const std::shared_ptr<const Volume>& grid)
    {
        for (size_t i = 0; i < m_Program.Grids.size(); ++i)
            if (m_Program.Grids[i] == grid)
                return static_cast<uint32_t>(i);
        m_Program.Grids.push_back(grid);
        return static_cast<uint32_t>(m_Program.Grids.size() - 1);
    }

    Program ProgramBuilder::Finish(const std::vector<Value>& outputs)
    {
        auto& code = m_Program.Code;
        // 使わない命令を落とす
        std::vector<uint8_t> live(code.size());
        for (Value o : outputs)
            live[o] = 1;
        for (size_t i = code.size(); i-- > 0;)
            if (live[i])
                for (Value v : {code[i].A, code[i].B, code[i].C})
                    if (v != kNone)
                        live[v] = 1;
        std::vector<size_t> last(code.size());
        for (size_t i = 0; i < code.size(); ++i)
            if (live[i])
                for (Value v : {code[i].A, code[i].B, code[i].C})
                    if (v != kNone)
                        last[v] = i;
        for (Value o : outputs)
            last[o] = code.size();
        // 線形走査。結果の書き込み先は、入力がまだ読まれている間は重ねない（レーンごとに書くため）
        std::vector<uint32_t> reg(code.size()), free;
        std::vector<Instruction> packed;
        uint32_t count = 0;
        for (size_t i = 0; i < code.size(); ++i)
        {
            if (!live[i])
                continue;
            Instruction in = code[i];
            uint32_t dst;
            if (free.empty())
                dst = count++;
            else
                dst = free.back(), free.pop_back();
            reg[i] = dst;
            const Value sources[3] = {in.A, in.B, in.C};
            in.Dst = dst;
            in.A = in.A == kNone ? 0 : reg[in.A];
            in.B = in.B == kNone ? 0 : reg[in.B];
            in.C = in.C == kNone ? 0 : reg[in.C];
            packed.push_back(in);
            for (int s = 0; s < 3; ++s)
                if (sources[s] != kNone && last[sources[s]] == i && (s < 1 || sources[s] != sources[0]) &&
                    (s < 2 || sources[s] != sources[1]))
                    free.push_back(reg[sources[s]]);
        }
        Program out = std::move(m_Program);
        out.Code = std::move(packed);
        out.Registers = count;
        out.Outputs.clear();
        for (Value o : outputs)
            out.Outputs.push_back(reg[o]);
        *this = {};
        return out;
    }
}
