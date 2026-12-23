#include "geometrysdf.h"
#include "geoparallel.h"
#include <numeric>

namespace GeoNodes
{
    namespace
    {
        SdfPtr FinishSdf(SdfNode&& n)
        {
            Hasher h;
            h.Add(static_cast<uint64_t>(n.What));
            h.Bytes(n.P.data(), sizeof(n.P));
            h.Add(n.A ? n.A->Hash : 0).Add(n.B ? n.B->Hash : 0).Add(n.Field ? n.Field->Hash : 0);
            h.Add(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(n.GridData.get())));
            n.Hash = h.Value;
            return std::make_shared<const SdfNode>(std::move(n));
        }
        SdfNode MakeSdf(SdfNode::Op op, const SdfPtr& a, std::initializer_list<float> parameters, float stepScale)
        {
            SdfNode n;
            n.What = op, n.A = a, n.StepScale = stepScale;
            std::copy(parameters.begin(), parameters.end(), n.P.begin());
            return n;
        }
    }

    SdfPtr SdfNode::Leaf(Op op, std::initializer_list<float> p) { return FinishSdf(MakeSdf(op, nullptr, p, 1)); }
    SdfPtr SdfNode::Combine(Op op, const SdfPtr& a, const SdfPtr& b, float smooth)
    {
        SdfNode n = MakeSdf(op, a, {smooth}, (std::min)(a->StepScale, b->StepScale));
        n.B = b;
        return FinishSdf(std::move(n));
    }
    SdfPtr SdfNode::Transform(const SdfPtr& a, const Matrix& matrix)
    {
        Matrix inverse;
        if (!matrix.InverseAffine(inverse))
            return a;
        // 距離の倍率は 3 軸の最小（非一様スケールでは下界になる）
        float scale = (std::numeric_limits<float>::max)();
        for (int i = 0; i < 3; ++i)
            scale = (std::min)(scale, Length({matrix.m[i][0], matrix.m[i][1], matrix.m[i][2]}));
        SdfNode n = MakeSdf(Op::Transform, a, {}, a->StepScale);
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 3; ++c)
                n.P[r * 3 + c] = inverse.m[r][c];
        // 倍率は P に空きが無いので、Offset / Shell と同じ乗算ノードを重ねず B 側の葉に持たせる
        SdfNode scaleLeaf;
        scaleLeaf.What = Op::Plane, scaleLeaf.P = {scale};
        n.B = FinishSdf(std::move(scaleLeaf));
        return FinishSdf(std::move(n));
    }
    SdfPtr SdfNode::Warp(Op op, const SdfPtr& a, std::initializer_list<float> p, float stepScale)
    {
        return FinishSdf(MakeSdf(op, a, p, a->StepScale * stepScale));
    }
    SdfPtr SdfNode::Displace(const SdfPtr& a, const FieldPtr& field, float stepScale)
    {
        SdfNode n = MakeSdf(Op::Displace, a, {}, a->StepScale * stepScale);
        n.Field = field;
        return FinishSdf(std::move(n));
    }
    SdfPtr SdfNode::FromGrid(const std::shared_ptr<const Volume>& grid)
    {
        SdfNode n = MakeSdf(Op::Grid, nullptr, {}, 0.8f);
        n.GridData = grid;
        return FinishSdf(std::move(n));
    }
    SdfPtr SdfNode::FromField(const FieldPtr& field, float stepScale)
    {
        SdfNode n = MakeSdf(Op::Custom, nullptr, {}, stepScale);
        n.Field = field;
        return FinishSdf(std::move(n));
    }
    SdfPtr SdfNode::Offset(const SdfPtr& a, float distance) { return FinishSdf(MakeSdf(Op::Offset, a, {distance}, a->StepScale)); }
    SdfPtr SdfNode::Shell(const SdfPtr& a, float thickness) { return FinishSdf(MakeSdf(Op::Shell, a, {thickness}, a->StepScale)); }

    namespace
    {
        using ProgramValue = ProgramBuilder::Value;
        constexpr ProgramValue kNone = ProgramBuilder::kNone;

        ProgramValue CompileNode(ProgramBuilder& b, const SdfNode& n, ProgramValue p)
        {
            const auto& P = n.P;
            using Op = SdfNode::Op;
            switch (n.What)
            {
                case Op::Sphere: return b.Emit(GEO_OP_SD_SPHERE, 1, p, kNone, kNone, {P[0]});
                case Op::Box: return b.Emit(GEO_OP_SD_BOX, 1, p, kNone, kNone, {P[0], P[1], P[2], P[3]});
                case Op::Capsule: return b.Emit(GEO_OP_SD_CAPSULE, 1, p, kNone, kNone, {P[0], P[1]});
                case Op::Torus: return b.Emit(GEO_OP_SD_TORUS, 1, p, kNone, kNone, {P[0], P[1]});
                case Op::Cylinder: return b.Emit(GEO_OP_SD_CYLINDER, 1, p, kNone, kNone, {P[0], P[1]});
                case Op::Plane: return b.Emit(GEO_OP_SD_PLANE, 1, p, kNone, kNone, {P[0], P[1], P[2], P[3]});
                case Op::Union:
                case Op::Intersect:
                case Op::Subtract: {
                    const ProgramValue left = CompileNode(b, *n.A, p), right = CompileNode(b, *n.B, p);
                    const uint32_t op = n.What == Op::Union       ? GEO_OP_SD_UNION
                                        : n.What == Op::Intersect ? GEO_OP_SD_INTERSECT
                                                                  : GEO_OP_SD_SUBTRACT;
                    return b.Emit(op, 1, left, right, kNone, {P[0]});
                }
                case Op::Transform: {
                    const ProgramValue q = b.Emit(GEO_OP_P_AFFINE, 3, p, kNone, kNone,
                                           {P[0], P[1], P[2], P[3], P[4], P[5], P[6], P[7], P[8], P[9], P[10], P[11]});
                    const ProgramValue d = CompileNode(b, *n.A, q);
                    const float scale = n.B->P[0];
                    return scale == 1 ? d : b.Emit(GEO_OP_MUL, 1, d, b.Constant({scale, 0, 0, 0}, 1));
                }
                case Op::Repeat:
                    return CompileNode(b, *n.A, b.Emit(GEO_OP_P_REPEAT, 3, p, kNone, kNone, {P[0], P[1], P[2], P[3], P[4], P[5]}));
                case Op::Twist: return CompileNode(b, *n.A, b.Emit(GEO_OP_P_TWIST, 3, p, kNone, kNone, {P[0]}));
                case Op::Bend: return CompileNode(b, *n.A, b.Emit(GEO_OP_P_BEND, 3, p, kNone, kNone, {P[0]}));
                case Op::Displace: {
                    const ProgramValue d = CompileNode(b, *n.A, p);
                    FieldCompiler field(b, p);
                    return b.Emit(GEO_OP_ADD, 1, d, field.Compile(n.Field));
                }
                case Op::Offset: return b.Emit(GEO_OP_SUB, 1, CompileNode(b, *n.A, p), b.Constant({P[0], 0, 0, 0}, 1));
                case Op::Shell:
                    return b.Emit(GEO_OP_SUB, 1, b.Emit(GEO_OP_ABS, 1, CompileNode(b, *n.A, p)), b.Constant({P[0] * 0.5f, 0, 0, 0}, 1));
                case Op::Grid: {
                    const Volume& g = *n.GridData;
                    return b.Emit(GEO_OP_SD_GRID, 1, p, kNone, kNone,
                                  {g.Origin.x, g.Origin.y, g.Origin.z, g.VoxelSize, float(g.Nx), float(g.Ny), float(g.Nz)},
                                  b.AddGrid(n.GridData));
                }
                case Op::Custom: {
                    FieldCompiler field(b, p);
                    return field.Compile(n.Field);
                }
            }
            return b.Constant({1, 0, 0, 0}, 1);
        }
    }

    Program CompileSdf(const SdfPtr& root)
    {
        ProgramBuilder b;
        const ProgramValue p = b.Position();
        return b.Finish({CompileNode(b, *root, p)});
    }

    // ============================================================ 表面抽出（Surface Nets / Dual Contouring）
    namespace
    {
        struct Lattice // 標本点の格子
        {
            int N[3];
            Float3 Origin;
            float H;

            size_t Count() const { return static_cast<size_t>(N[0]) * N[1] * N[2]; }
            size_t Index(int x, int y, int z) const { return x + static_cast<size_t>(N[0]) * (y + static_cast<size_t>(N[1]) * z); }
            Float3 At(int x, int y, int z) const { return Origin + Float3(float(x), float(y), float(z)) * H; }
        };

        // (AᵀA + λI) x = Aᵀb を解く。平均点からのずれ x を返す（角の復元。平らな面では x ≈ 0）
        Float3 SolveQef(const Float3* n, const Float3* p, int count, const Float3& mean)
        {
            double a00 = 0, a01 = 0, a02 = 0, a11 = 0, a12 = 0, a22 = 0, b0 = 0, b1 = 0, b2 = 0;
            for (int i = 0; i < count; ++i)
            {
                const double d = Dot(n[i], p[i] - mean);
                a00 += n[i].x * n[i].x, a01 += n[i].x * n[i].y, a02 += n[i].x * n[i].z;
                a11 += n[i].y * n[i].y, a12 += n[i].y * n[i].z, a22 += n[i].z * n[i].z;
                b0 += n[i].x * d, b1 += n[i].y * d, b2 += n[i].z * d;
            }
            const double lambda = 0.02 * count;
            a00 += lambda, a11 += lambda, a22 += lambda;
            const double c00 = a11 * a22 - a12 * a12, c01 = a02 * a12 - a01 * a22, c02 = a01 * a12 - a02 * a11;
            const double det = a00 * c00 + a01 * c01 + a02 * c02;
            const double c11 = a00 * a22 - a02 * a02, c12 = a01 * a02 - a00 * a12, c22 = a00 * a11 - a01 * a01;
            return {float((c00 * b0 + c01 * b1 + c02 * b2) / det), float((c01 * b0 + c11 * b1 + c12 * b2) / det),
                    float((c02 * b0 + c12 * b1 + c22 * b2) / det)};
        }

        Mesh Nets(const Lattice& g, const std::vector<float>& d, const Program* sharp)
        {
            const int cx = g.N[0] - 1, cy = g.N[1] - 1, cz = g.N[2] - 1;
            static constexpr int edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3},
                                                 {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
            struct Slice
            {
                std::vector<Float3> Positions;
                std::vector<int32_t> Quads;
            };
            std::vector<Slice> slices(cz);
            std::vector<int32_t> cell(static_cast<size_t>(cx) * cy * cz, -1);
            const auto cellIndex = [&](int x, int y, int z) { return x + static_cast<size_t>(cx) * (y + static_cast<size_t>(cy) * z); };

            ParallelFor(cz, 1, [&](size_t zb, size_t ze) {
                std::vector<Float3> crossing, normals;
                std::vector<int> counts;
                std::vector<Float3> lows;
                for (size_t z = zb; z < ze; ++z)
                {
                    Slice& s = slices[z];
                    crossing.clear(), counts.clear(), lows.clear();
                    for (int y = 0; y < cy; ++y)
                        for (int x = 0; x < cx; ++x)
                        {
                            float v[8];
                            unsigned mask = 0;
                            for (int k = 0; k < 8; ++k)
                            {
                                v[k] = d[g.Index(x + (k & 1), y + (k >> 1 & 1), static_cast<int>(z) + (k >> 2))];
                                mask |= (v[k] < 0 ? 1u : 0u) << k;
                            }
                            if (mask == 0 || mask == 255)
                                continue;
                            Float3 sum;
                            int n = 0;
                            const Float3 low = g.At(x, y, static_cast<int>(z));
                            for (const auto& e : edges)
                            {
                                if (((mask >> e[0]) & 1) == ((mask >> e[1]) & 1))
                                    continue;
                                const float t = std::clamp(v[e[0]] / (v[e[0]] - v[e[1]]), 0.0f, 1.0f);
                                const Float3 a(float(e[0] & 1), float(e[0] >> 1 & 1), float(e[0] >> 2));
                                const Float3 b(float(e[1] & 1), float(e[1] >> 1 & 1), float(e[1] >> 2));
                                const Float3 p = low + Lerp(a, b, t) * g.H;
                                sum += p, ++n;
                                if (sharp)
                                    crossing.push_back(p);
                            }
                            cell[cellIndex(x, y, static_cast<int>(z))] = static_cast<int32_t>(s.Positions.size());
                            s.Positions.push_back(sum / static_cast<float>(n));
                            if (sharp)
                                counts.push_back(n), lows.push_back(low);
                        }
                    if (sharp && !crossing.empty())
                    {
                        // 交点での勾配（中心差分）を 1 度にまとめて評価する
                        const float h = g.H * 0.05f;
                        std::vector<Float3> probes(crossing.size() * 6);
                        std::vector<float> values(probes.size());
                        for (size_t i = 0; i < crossing.size(); ++i)
                            for (int axis = 0; axis < 3; ++axis)
                                for (int side = 0; side < 2; ++side)
                                {
                                    Float3 q = crossing[i];
                                    q[axis] += side ? -h : h;
                                    probes[i * 6 + axis * 2 + side] = q;
                                }
                        sharp->RunScalar(probes.data(), probes.size(), values.data(), false);
                        normals.resize(crossing.size());
                        for (size_t i = 0; i < crossing.size(); ++i)
                            normals[i] = Normalize({values[i * 6] - values[i * 6 + 1], values[i * 6 + 2] - values[i * 6 + 3],
                                                    values[i * 6 + 4] - values[i * 6 + 5]}, {0, 0, 0});
                        size_t at = 0;
                        for (size_t i = 0; i < s.Positions.size(); at += counts[i++])
                        {
                            const Float3 p = s.Positions[i] + SolveQef(&normals[at], &crossing[at], counts[i], s.Positions[i]);
                            // セルの外へ出た解は面の裏返りの原因になるので、セルの中に収める
                            if (IsFinite(p))
                                s.Positions[i] = Min(Max(p, lows[i]), lows[i] + Float3(g.H));
                        }
                    }
                }
            });
            std::vector<int32_t> base(cz + 1);
            for (int z = 0; z < cz; ++z)
                base[z + 1] = base[z] + static_cast<int32_t>(slices[z].Positions.size());

            ParallelFor(cz, 1, [&](size_t zb, size_t ze) {
                for (int z = static_cast<int>(zb); z < static_cast<int>(ze); ++z)
                {
                    Slice& s = slices[z];
                    const auto id = [&](int x, int y, int k) { return base[k] + cell[cellIndex(x, y, k)]; };
                    const auto quad = [&](int32_t a, int32_t b, int32_t c, int32_t e, bool flip) {
                        if (flip)
                            std::swap(b, e);
                        s.Quads.insert(s.Quads.end(), {a, b, c, e});
                    };
                    for (int y = 0; y < cy; ++y)
                        for (int x = 0; x < cx; ++x)
                        {
                            const bool inside = d[g.Index(x, y, z)] < 0;
                            if (y > 0 && z > 0 && inside != (d[g.Index(x + 1, y, z)] < 0))
                                quad(id(x, y - 1, z - 1), id(x, y, z - 1), id(x, y, z), id(x, y - 1, z), !inside);
                            if (x > 0 && z > 0 && inside != (d[g.Index(x, y + 1, z)] < 0))
                                quad(id(x - 1, y, z - 1), id(x - 1, y, z), id(x, y, z), id(x, y, z - 1), !inside);
                            if (x > 0 && y > 0 && inside != (d[g.Index(x, y, z + 1)] < 0))
                                quad(id(x - 1, y - 1, z), id(x, y - 1, z), id(x, y, z), id(x - 1, y, z), !inside);
                        }
                }
            });

            Mesh out;
            std::vector<Float3> positions;
            std::vector<int32_t> corners;
            positions.reserve(base[cz]);
            for (const auto& s : slices)
            {
                positions.insert(positions.end(), s.Positions.begin(), s.Positions.end());
                corners.insert(corners.end(), s.Quads.begin(), s.Quads.end());
            }
            std::vector<int32_t> offsets(corners.size() / 4 + 1);
            for (size_t i = 0; i < offsets.size(); ++i)
                offsets[i] = static_cast<int32_t>(i * 4);
            out.Positions.Set(std::move(positions));
            out.CornerVerts.Set(std::move(corners));
            out.FaceOffsets.Set(std::move(offsets));
            out.SmoothShade = !sharp;
            return out;
        }

        // 要求した間隔で上限を超えるなら、収まるまで間隔を広げる
        float FitVoxel(const Float3& size, float voxel, size_t maxCells)
        {
            voxel = (std::max)(voxel, 1e-5f);
            for (int i = 0; i < 64; ++i)
            {
                const double n = (std::ceil(double(size.x) / voxel) + 3) * (std::ceil(double(size.y) / voxel) + 3) *
                                 (std::ceil(double(size.z) / voxel) + 3);
                if (n <= static_cast<double>(maxCells))
                    break;
                voxel *= (std::max)(1.01f, static_cast<float>(std::cbrt(n / static_cast<double>(maxCells))));
            }
            return voxel;
        }

        Lattice MakeLattice(const Bounds& box, float voxel)
        {
            Lattice g;
            g.H = voxel;
            const Float3 size = box.Size();
            for (int a = 0; a < 3; ++a)
                g.N[a] = static_cast<int>(std::ceil(size[a] / voxel - 1e-4f)) + 3; // 外側に 1 層の余白
            const Float3 extent(float(g.N[0] - 1), float(g.N[1] - 1), float(g.N[2] - 1));
            g.Origin = box.Center() - extent * (voxel * 0.5f);
            return g;
        }

        // 範囲の境界で面が切れたとき、穴にせず蓋をする
        void CloseBorder(const Lattice& g, std::vector<float>& d)
        {
            const float outside = g.H * 0.5f;
            for (int z = 0; z < g.N[2]; ++z)
                for (int y = 0; y < g.N[1]; ++y)
                {
                    const bool whole = z == 0 || z == g.N[2] - 1 || y == 0 || y == g.N[1] - 1;
                    for (int x = 0; x < g.N[0]; x += whole ? 1 : g.N[0] - 1)
                    {
                        float& v = d[g.Index(x, y, z)];
                        v = (std::max)(v, outside);
                    }
                }
        }
    }

    Mesh ExtractSurface(const Program& distance, const Bounds& box, const SurfaceSettings& settings, float& actual)
    {
        actual = settings.VoxelSize;
        if (!box.Valid() || !IsFinite(box.Lo) || !IsFinite(box.Hi))
            return {};
        actual = FitVoxel(box.Size(), settings.VoxelSize, settings.MaxCells);
        const Lattice g = MakeLattice(box, actual);
        std::vector<float> d(g.Count());
        // 面が格子点とほぼ重なると、丸め誤差で符号がまだらになり面が壊れる。ごく小さい値は外側にそろえる
        const float tiny = g.H * 1e-3f;
        const auto clean = [&](float raw) {
            const float v = std::isfinite(raw) ? raw - settings.Threshold : g.H;
            return std::fabs(v) < tiny ? tiny : v;
        };
        // 8 点角の塊ごとに中心の距離を見て、面が届かない塊は中心の値で埋める（符号だけが使われる）。
        // StepScale は推定値なので、必要な距離に 1.5 倍の余裕を取る
        constexpr int kBlock = 8;
        const int bx = (g.N[0] + kBlock - 1) / kBlock, by = (g.N[1] + kBlock - 1) / kBlock, bz = (g.N[2] + kBlock - 1) / kBlock;
        std::vector<float> center(static_cast<size_t>(bx) * by * bz);
        if (settings.StepScale > 0)
        {
            std::vector<Float3> p(center.size());
            for (size_t i = 0; i < p.size(); ++i)
                p[i] = g.Origin + Float3(float(i % bx) + 0.5f, float(i / bx % by) + 0.5f, float(i / (size_t(bx) * by)) + 0.5f) * (g.H * kBlock) - Float3(g.H * 0.5f);
            distance.RunScalar(p.data(), p.size(), center.data());
        }
        const float reach = settings.StepScale > 0 ? 1.5f * std::sqrt(3.0f) * 0.5f * kBlock * g.H / settings.StepScale : 0;
        ParallelFor(center.size(), 1, [&](size_t begin, size_t end) {
            Float3 p[kBlock * kBlock * kBlock];
            float value[kBlock * kBlock * kBlock];
            for (size_t block = begin; block < end; ++block)
            {
                const int x0 = static_cast<int>(block % bx) * kBlock, y0 = static_cast<int>(block / bx % by) * kBlock, z0 = static_cast<int>(block / (static_cast<size_t>(bx) * by)) * kBlock;
                const int x1 = (std::min)(x0 + kBlock, g.N[0]), y1 = (std::min)(y0 + kBlock, g.N[1]), z1 = (std::min)(z0 + kBlock, g.N[2]);
                const bool skip = settings.StepScale > 0 && std::isfinite(center[block]) && std::fabs(center[block] - settings.Threshold) > reach;
                size_t n = 0;
                if (!skip)
                {
                    for (int z = z0; z < z1; ++z)
                        for (int y = y0; y < y1; ++y)
                            for (int x = x0; x < x1; ++x)
                                p[n++] = g.At(x, y, z);
                    distance.RunScalar(p, n, value, false);
                }
                n = 0;
                for (int z = z0; z < z1; ++z)
                    for (int y = y0; y < y1; ++y)
                        for (int x = x0; x < x1; ++x)
                            d[g.Index(x, y, z)] = skip ? center[block] - settings.Threshold : clean(value[n++]);
            }
        });
        CloseBorder(g, d);
        return Nets(g, d, settings.Sharp ? &distance : nullptr);
    }

    Mesh ExtractSurface(const Volume& volume, float threshold)
    {
        if (volume.Nx < 2 || volume.Ny < 2 || volume.Nz < 2)
            return {};
        // 密度は大きいほど内側。1 層の余白を付けて閉じる
        Lattice g;
        g.N[0] = volume.Nx + 2, g.N[1] = volume.Ny + 2, g.N[2] = volume.Nz + 2;
        g.H = volume.VoxelSize;
        g.Origin = volume.Origin - Float3(volume.VoxelSize);
        std::vector<float> d(g.Count(), (std::max)(threshold - volume.Background, 1e-4f));
        for (int z = 0; z < volume.Nz; ++z)
            for (int y = 0; y < volume.Ny; ++y)
                for (int x = 0; x < volume.Nx; ++x)
                    d[g.Index(x + 1, y + 1, z + 1)] = threshold - volume.Values[volume.Index(x, y, z)];
        CloseBorder(g, d);
        return Nets(g, d, nullptr);
    }

    Volume RasterizeField(const FieldPtr& field, const Bounds& box, float voxelSize, float& actual)
    {
        Volume v;
        if (!box.Valid())
            return v;
        actual = FitVoxel(box.Size(), voxelSize, 192u * 192u * 192u);
        v.VoxelSize = actual;
        v.Origin = box.Lo;
        const Float3 cells = box.Size() / actual;
        v.Nx = static_cast<int>(std::ceil(cells.x - 1e-4f)) + 1, v.Ny = static_cast<int>(std::ceil(cells.y - 1e-4f)) + 1,
        v.Nz = static_cast<int>(std::ceil(cells.z - 1e-4f)) + 1;
        v.Nx = (std::max)(v.Nx, 2), v.Ny = (std::max)(v.Ny, 2), v.Nz = (std::max)(v.Nz, 2);
        std::vector<Float3> p(v.Count());
        ParallelFor(p.size(), 16384, [&](size_t b, size_t e) {
            for (size_t i = b; i < e; ++i)
                p[i] = v.Position(i);
        });
        v.Values.Set(EvaluateAs<float>(FieldContext::On(p), field));
        return v;
    }

    Volume MeshToDistance(const Mesh& mesh, float voxelSize, float band, float& actual)
    {
        Volume v;
        const Bounds box = mesh.ComputeBounds();
        if (!box.Valid() || mesh.FaceCount() == 0)
            return v;
        const TriangleTree tree(mesh);
        const Bounds grown = box.Expanded((std::max)(band, voxelSize));
        actual = FitVoxel(grown.Size(), voxelSize, 128u * 128u * 128u);
        v.VoxelSize = actual;
        const Lattice g = MakeLattice(grown, actual);
        v.Origin = g.Origin, v.Nx = g.N[0], v.Ny = g.N[1], v.Nz = g.N[2];
        std::vector<float> d(g.Count());
        ParallelFor(static_cast<size_t>(g.N[1]) * g.N[2], 4, [&](size_t begin, size_t end) {
            for (size_t row = begin; row < end; ++row)
            {
                const int y = static_cast<int>(row % g.N[1]), z = static_cast<int>(row / g.N[1]);
                float previous = 0;
                bool inside = false;
                for (int x = 0; x < g.N[0]; ++x)
                {
                    const Float3 p = g.At(x, y, z);
                    // 隣の距離 + 格子間隔が探索の上限になる
                    const float limit = x ? previous + g.H * 1.001f : (std::numeric_limits<float>::max)();
                    const float distance = std::sqrt(tree.Nearest(p, x ? limit * limit : limit).Distance2);
                    // 前の点が面から格子間隔より離れていれば、間に面は無いので符号は変わらない
                    if (x == 0 || previous <= g.H)
                        inside = tree.WindingNumber(p) > 0.5f;
                    d[g.Index(x, y, z)] = inside ? -distance : distance;
                    previous = distance;
                }
            }
        });
        v.Values.Set(std::move(d));
        return v;
    }

    // ============================================================ TriangleTree
    TriangleTree::TriangleTree(const Mesh& mesh) : m_Mesh(Triangulated(mesh))
    {
        m_Order.resize(m_Mesh.FaceCount());
        std::iota(m_Order.begin(), m_Order.end(), 0);
        m_Nodes.reserve(m_Order.size());
        if (!m_Order.empty())
            Build(0, static_cast<int32_t>(m_Order.size()));
    }

    int32_t TriangleTree::Build(int32_t begin, int32_t end)
    {
        const int32_t index = static_cast<int32_t>(m_Nodes.size());
        m_Nodes.emplace_back();
        Node node;
        node.Begin = begin, node.End = end;
        Bounds centers;
        float areaSum = 0;
        const auto corner = [&](int32_t t, int k) { return m_Mesh.Positions[m_Mesh.CornerVerts[t * 3 + k]]; };
        for (int32_t i = begin; i < end; ++i)
        {
            const Float3 a = corner(m_Order[i], 0), b = corner(m_Order[i], 1), c = corner(m_Order[i], 2);
            node.Box.Add(a), node.Box.Add(b), node.Box.Add(c);
            const Float3 center = (a + b + c) / 3.0f, area = Cross(b - a, c - a) * 0.5f;
            centers.Add(center);
            node.Dipole += area;
            node.Center += center * Length(area);
            areaSum += Length(area);
        }
        node.Center = areaSum > 0 ? node.Center / areaSum : node.Box.Center();
        for (int i = 0; i < 8; ++i)
            node.Radius = (std::max)(node.Radius, Length(Float3{i & 1 ? node.Box.Hi.x : node.Box.Lo.x, i & 2 ? node.Box.Hi.y : node.Box.Lo.y,
                                                                i & 4 ? node.Box.Hi.z : node.Box.Lo.z} - node.Center));
        if (end - begin > 4)
        {
            const Float3 size = centers.Size();
            const int axis = size.x >= size.y && size.x >= size.z ? 0 : (size.y >= size.z ? 1 : 2);
            const int32_t middle = (begin + end) / 2;
            const auto key = [&](int32_t t) { return corner(t, 0)[axis] + corner(t, 1)[axis] + corner(t, 2)[axis]; };
            std::nth_element(m_Order.begin() + begin, m_Order.begin() + middle, m_Order.begin() + end, [&](int32_t a, int32_t b) {
                const float ka = key(a), kb = key(b);
                return ka != kb ? ka < kb : a < b;
            });
            node.Left = Build(begin, middle);
            node.Right = Build(middle, end);
        }
        m_Nodes[index] = node;
        return index;
    }

    namespace
    {
        // 三角形上の最近点（Ericson, Real-Time Collision Detection 5.1.5 の領域分けを独自に記述）
        Float3 ClosestBarycentric(const Float3& p, const Float3& a, const Float3& b, const Float3& c)
        {
            const Float3 ab = b - a, ac = c - a, ap = p - a;
            const float d1 = Dot(ab, ap), d2 = Dot(ac, ap);
            if (d1 <= 0 && d2 <= 0)
                return {1, 0, 0};
            const Float3 bp = p - b;
            const float d3 = Dot(ab, bp), d4 = Dot(ac, bp);
            if (d3 >= 0 && d4 <= d3)
                return {0, 1, 0};
            const float vc = d1 * d4 - d3 * d2;
            if (vc <= 0 && d1 >= 0 && d3 <= 0)
            {
                const float t = d1 / (std::max)(d1 - d3, 1e-30f);
                return {1 - t, t, 0};
            }
            const Float3 cp = p - c;
            const float d5 = Dot(ab, cp), d6 = Dot(ac, cp);
            if (d6 >= 0 && d5 <= d6)
                return {0, 0, 1};
            const float vb = d5 * d2 - d1 * d6;
            if (vb <= 0 && d2 >= 0 && d6 <= 0)
            {
                const float t = d2 / (std::max)(d2 - d6, 1e-30f);
                return {1 - t, 0, t};
            }
            const float va = d3 * d6 - d5 * d4;
            if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0)
            {
                const float t = (d4 - d3) / (std::max)((d4 - d3) + (d5 - d6), 1e-30f);
                return {0, 1 - t, t};
            }
            const float sum = va + vb + vc;
            if (!(sum > 0))
                return {1, 0, 0};
            return {va / sum, vb / sum, vc / sum};
        }
        float BoxDistance2(const Bounds& b, const Float3& p)
        {
            const Float3 q = Max(Max(b.Lo - p, p - b.Hi), Float3(0.0f));
            return Dot(q, q);
        }
    }

    TriangleTree::Hit TriangleTree::Nearest(const Float3& p, float maxDistance2) const
    {
        Hit best;
        best.Distance2 = maxDistance2;
        if (m_Nodes.empty())
            return best;
        int32_t stack[64];
        int depth = 0;
        stack[depth++] = 0;
        while (depth)
        {
            const Node& n = m_Nodes[stack[--depth]];
            if (BoxDistance2(n.Box, p) > best.Distance2)
                continue;
            if (n.Left < 0)
            {
                for (int32_t i = n.Begin; i < n.End; ++i)
                {
                    const int32_t t = m_Order[i];
                    const Float3 a = m_Mesh.Positions[m_Mesh.CornerVerts[t * 3]], b = m_Mesh.Positions[m_Mesh.CornerVerts[t * 3 + 1]],
                                 c = m_Mesh.Positions[m_Mesh.CornerVerts[t * 3 + 2]];
                    const Float3 w = ClosestBarycentric(p, a, b, c);
                    const Float3 q = a * w.x + b * w.y + c * w.z;
                    const float d2 = Dot(p - q, p - q);
                    if (d2 < best.Distance2 || (best.Triangle < 0 && d2 <= best.Distance2))
                        best = {d2, q, w, t};
                }
                continue;
            }
            const float dl = BoxDistance2(m_Nodes[n.Left].Box, p), dr = BoxDistance2(m_Nodes[n.Right].Box, p);
            stack[depth++] = dl <= dr ? n.Right : n.Left; // 近い方を後に積んで先に調べる
            stack[depth++] = dl <= dr ? n.Left : n.Right;
        }
        return best;
    }

    float TriangleTree::WindingNumber(const Float3& p) const
    {
        if (m_Nodes.empty())
            return 0;
        double sum = 0;
        int32_t stack[64];
        int depth = 0;
        stack[depth++] = 0;
        while (depth)
        {
            const Node& n = m_Nodes[stack[--depth]];
            const Float3 r = n.Center - p;
            const float distance = Length(r);
            if (distance > n.Radius * 2.5f)
            {
                sum += Dot(n.Dipole, r) / (static_cast<double>(distance) * distance * distance);
                continue;
            }
            if (n.Left >= 0)
            {
                stack[depth++] = n.Left, stack[depth++] = n.Right;
                continue;
            }
            for (int32_t i = n.Begin; i < n.End; ++i)
            {
                const int32_t t = m_Order[i];
                const Float3 a = m_Mesh.Positions[m_Mesh.CornerVerts[t * 3]] - p, b = m_Mesh.Positions[m_Mesh.CornerVerts[t * 3 + 1]] - p,
                             c = m_Mesh.Positions[m_Mesh.CornerVerts[t * 3 + 2]] - p;
                const double la = Length(a), lb = Length(b), lc = Length(c);
                const double numerator = Dot(a, Cross(b, c));
                const double denominator = la * lb * lc + Dot(a, b) * lc + Dot(b, c) * la + Dot(c, a) * lb;
                if (numerator != 0 || denominator != 0)
                    sum += 2 * std::atan2(numerator, denominator);
            }
        }
        return static_cast<float>(sum / (4 * kPi));
    }

    // ============================================================ PointGrid
    PointGrid::PointGrid(const std::vector<Float3>& points, float cellSize) : m_Points(points), m_Cell((std::max)(cellSize, 1e-6f))
    {
        size_t slots = 16;
        while (slots < points.size() * 2)
            slots *= 2;
        m_Head.assign(slots, -1);
        m_Next.assign(points.size(), -1);
        for (size_t i = points.size(); i-- > 0;) // 番号の小さい点が先に来るよう、後ろから積む
        {
            const Float3& p = points[i];
            const size_t s = Slot(Cell(p.x), Cell(p.y), Cell(p.z));
            m_Next[i] = m_Head[s], m_Head[s] = static_cast<int32_t>(i);
            m_Box.Add(p);
        }
    }

    int32_t PointGrid::Nearest(const Float3& p, float& distance2) const
    {
        int32_t best = -1;
        distance2 = (std::numeric_limits<float>::max)();
        if (m_Points.empty())
            return best;
        const auto consider = [&](int32_t i, float d2) {
            if (d2 < distance2 || (d2 == distance2 && i < best))
                best = i, distance2 = d2;
        };
        // 半径を倍々に広げる。見つかった距離が半径以内なら確定
        for (float radius = m_Cell; radius <= m_Cell * 8; radius *= 2)
        {
            Visit(p, radius, consider);
            if (best >= 0)
                return best;
        }
        for (size_t i = 0; i < m_Points.size(); ++i) // 遠く離れた点は総当たり
        {
            const Float3 d = m_Points[i] - p;
            consider(static_cast<int32_t>(i), Dot(d, d));
        }
        return best;
    }
}
