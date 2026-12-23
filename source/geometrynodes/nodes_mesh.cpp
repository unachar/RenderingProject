// メッシュの生成と加工
#include "geoparallel.h"
#include "nodehelpers.h"

namespace GeoNodes
{
    namespace
    {
        constexpr SocketUse kField = SocketUse::Field;

        // UV 付きでメッシュを組み立てる
        struct Builder
        {
            std::vector<Float3> P;
            std::vector<int32_t> Corners, Offsets{0};
            std::vector<Float3> Uv;

            int32_t Vertex(const Float3& p) { return P.push_back(p), static_cast<int32_t>(P.size() - 1); }
            void Face(std::initializer_list<std::pair<int32_t, Float2>> corners)
            {
                for (const auto& [v, uv] : corners)
                    Corners.push_back(v), Uv.push_back({uv.x, uv.y, 0});
                Offsets.push_back(static_cast<int32_t>(Corners.size()));
            }
            void Corner(int32_t v, Float2 uv) { Corners.push_back(v), Uv.push_back({uv.x, uv.y, 0}); }
            void End() { Offsets.push_back(static_cast<int32_t>(Corners.size())); }
            GeometrySet Finish(bool smooth)
            {
                Mesh m;
                m.Positions.Set(std::move(P)), m.CornerVerts.Set(std::move(Corners)), m.FaceOffsets.Set(std::move(Offsets));
                m.Attributes.Set("uv", Domain::Corner, std::move(Uv));
                m.SmoothShade = smooth;
                GeometrySet g;
                g.Set(std::move(m));
                return g;
            }
        };

        GeometrySet MakeGrid(float sizeX, float sizeZ, int vx, int vz)
        {
            vx = (std::max)(vx, 2), vz = (std::max)(vz, 2);
            Mesh m;
            std::vector<Float3> p(static_cast<size_t>(vx) * vz);
            const size_t faces = static_cast<size_t>(vx - 1) * (vz - 1);
            std::vector<int32_t> corners(faces * 4), offsets(faces + 1);
            std::vector<Float3> uv(faces * 4);
            ParallelFor(vz, 64, [&](size_t b, size_t e) {
                for (size_t z = b; z < e; ++z)
                    for (int x = 0; x < vx; ++x)
                        p[x + z * vx] = {(float(x) / float(vx - 1) - 0.5f) * sizeX, 0, (float(z) / float(vz - 1) - 0.5f) * sizeZ};
                for (size_t z = b; z < (std::min)(e, size_t(vz - 1)); ++z)
                    for (int x = 0; x < vx - 1; ++x)
                    {
                        const size_t f = x + z * (vx - 1);
                        const int32_t v = static_cast<int32_t>(x + z * vx);
                        const int32_t ids[4] = {v, v + vx, v + vx + 1, v + 1};
                        const int dx[4] = {0, 0, 1, 1}, dz[4] = {0, 1, 1, 0};
                        for (int k = 0; k < 4; ++k)
                            corners[f * 4 + k] = ids[k],
                                             uv[f * 4 + k] = {float(x + dx[k]) / float(vx - 1), float(z + dz[k]) / float(vz - 1), 0};
                    }
            });
            for (size_t i = 0; i < offsets.size(); ++i)
                offsets[i] = static_cast<int32_t>(i * 4);
            m.Positions.Set(std::move(p)), m.CornerVerts.Set(std::move(corners)), m.FaceOffsets.Set(std::move(offsets));
            m.Attributes.Set("uv", Domain::Corner, std::move(uv));
            m.GridX = vx, m.GridZ = vz, m.SmoothShade = true;
            GeometrySet g;
            g.Set(std::move(m));
            return g;
        }

        // 母線（半径, 高さ）を Y 軸まわりに回す。半径 0 の端は 1 点にまとめる
        GeometrySet Revolve(const std::vector<Float2>& profile, int segments, bool smooth)
        {
            segments = (std::max)(segments, 3);
            Builder b;
            std::vector<std::vector<int32_t>> rings;
            float length = 0;
            std::vector<float> along{0};
            for (size_t i = 1; i < profile.size(); ++i)
                along.push_back(length += std::hypot(profile[i].x - profile[i - 1].x, profile[i].y - profile[i - 1].y));
            for (const auto& q : profile)
            {
                std::vector<int32_t> ring;
                if (q.x <= 1e-7f)
                    ring.push_back(b.Vertex({0, q.y, 0}));
                else
                    for (int s = 0; s < segments; ++s)
                    {
                        const float a = 2 * kPi * float(s) / float(segments);
                        ring.push_back(b.Vertex({q.x * std::cos(a), q.y, q.x * std::sin(a)}));
                    }
                rings.push_back(std::move(ring));
            }
            for (size_t i = 0; i + 1 < rings.size(); ++i)
            {
                const auto &lo = rings[i], &hi = rings[i + 1];
                const float v0 = length > 0 ? along[i] / length : 0, v1 = length > 0 ? along[i + 1] / length : 1;
                if (lo.size() == 1 && hi.size() == 1)
                    continue;
                for (int s = 0; s < segments; ++s)
                {
                    const int n = (s + 1) % segments;
                    const float u0 = float(s) / float(segments), u1 = float(s + 1) / float(segments);
                    if (lo.size() == 1)
                        b.Face({{lo[0], {(u0 + u1) * 0.5f, v0}}, {hi[s], {u0, v1}}, {hi[n], {u1, v1}}});
                    else if (hi.size() == 1)
                        b.Face({{lo[s], {u0, v0}}, {hi[0], {(u0 + u1) * 0.5f, v1}}, {lo[n], {u1, v0}}});
                    else
                        b.Face({{lo[s], {u0, v0}}, {hi[s], {u0, v1}}, {hi[n], {u1, v1}}, {lo[n], {u1, v0}}});
                }
            }
            return b.Finish(smooth);
        }

        void Cap(Builder& b, const std::vector<int32_t>& ring, bool up)
        {
            const int n = static_cast<int>(ring.size());
            for (int k = 0; k < n; ++k)
            {
                const int s = up ? n - 1 - k : k;
                const float a = 2 * kPi * float(s) / float(n);
                b.Corner(ring[s], {0.5f + 0.5f * std::cos(a), 0.5f + 0.5f * std::sin(a)});
            }
            b.End();
        }

        GeometrySet MakeCylinder(float bottom, float top, float height, int segments, int rings, bool caps)
        {
            segments = std::clamp(segments, 3, 2048), rings = std::clamp(rings, 1, 1024);
            std::vector<Float2> profile;
            for (int i = 0; i <= rings; ++i)
            {
                const float t = float(i) / float(rings);
                profile.push_back({Lerp(bottom, top, t), (t - 0.5f) * height});
            }
            GeometrySet g = Revolve(profile, segments, false);
            if (!caps)
                return g;
            Builder b;
            const Mesh& side = *g.MeshData;
            b.P = side.Positions.Get(), b.Corners = side.CornerVerts.Get(), b.Offsets = side.FaceOffsets.Get();
            b.Uv = std::get<std::vector<Float3>>(*side.Attributes.Find("uv")->Data);
            std::vector<int32_t> ring(segments);
            if (bottom > 1e-7f)
            {
                std::iota(ring.begin(), ring.end(), 0);
                Cap(b, ring, false);
            }
            if (top > 1e-7f)
            {
                std::iota(ring.begin(), ring.end(), static_cast<int32_t>(b.P.size()) - segments);
                Cap(b, ring, true);
            }
            return b.Finish(false);
        }

        GeometrySet MakeCube(const Float3& size, int nx, int ny, int nz)
        {
            // 面ごとの格子を作り、辺と角の頂点を整数座標で共有する
            const int n[3] = {std::clamp(nx, 2, 1024) - 1, std::clamp(ny, 2, 1024) - 1, std::clamp(nz, 2, 1024) - 1};
            Builder b;
            std::unordered_map<uint64_t, int32_t> ids;
            const auto vertex = [&](const int (&c)[3]) {
                const uint64_t key = uint64_t(c[0]) | uint64_t(c[1]) << 20 | uint64_t(c[2]) << 40;
                const auto [it, added] = ids.try_emplace(key, 0);
                if (added)
                    it->second = b.Vertex({(float(c[0]) / float(n[0]) - 0.5f) * size.x, (float(c[1]) / float(n[1]) - 0.5f) * size.y, (float(c[2]) / float(n[2]) - 0.5f) * size.z});
                return it->second;
            };
            for (int axis = 0; axis < 3; ++axis)
                for (int side = 0; side < 2; ++side)
                {
                    const int u = (axis + 1) % 3, v = (axis + 2) % 3;
                    for (int j = 0; j < n[v]; ++j)
                        for (int i = 0; i < n[u]; ++i)
                        {
                            const int du[4] = {0, 1, 1, 0}, dv[4] = {0, 0, 1, 1};
                            for (int k = 0; k < 4; ++k)
                            {
                                const int q = side ? k : 3 - k;
                                int c[3];
                                c[axis] = side ? n[axis] : 0, c[u] = i + du[q], c[v] = j + dv[q];
                                b.Corner(vertex(c), {float(c[u]) / float(n[u]), float(c[v]) / float(n[v])});
                            }
                            b.End();
                        }
                }
            return b.Finish(false);
        }

        GeometrySet MakeIcosphere(float radius, int subdivisions)
        {
            const float t = (1 + std::sqrt(5.0f)) / 2;
            std::vector<Float3> p;
            for (const Float3& v : {Float3{-1, t, 0}, {1, t, 0}, {-1, -t, 0}, {1, -t, 0}, {0, -1, t}, {0, 1, t}, {0, -1, -t}, {0, 1, -t}, {t, 0, -1}, {t, 0, 1}, {-t, 0, -1}, {-t, 0, 1}})
                p.push_back(Normalize(v));
            std::vector<int32_t> f{0, 11, 5, 0, 5, 1, 0, 1, 7, 0, 7, 10, 0, 10, 11, 1, 5, 9, 5, 11, 4, 11, 10, 2, 10, 7, 6, 7, 1, 8,
                                   3, 9, 4, 3, 4, 2, 3, 2, 6, 3, 6, 8, 3, 8, 9, 4, 9, 5, 2, 4, 11, 6, 2, 10, 8, 6, 7, 9, 8, 1};
            for (int s = 0; s < std::clamp(subdivisions, 0, 9); ++s)
            {
                std::unordered_map<uint64_t, int32_t> middle;
                middle.reserve(f.size());
                const auto mid = [&](int32_t a, int32_t b) {
                    const uint64_t key = uint64_t((std::min)(a, b)) << 32 | uint32_t((std::max)(a, b));
                    const auto [it, added] = middle.try_emplace(key, static_cast<int32_t>(p.size()));
                    if (added)
                        p.push_back(Normalize(p[a] + p[b]));
                    return it->second;
                };
                std::vector<int32_t> next;
                next.reserve(f.size() * 4);
                for (size_t i = 0; i < f.size(); i += 3)
                {
                    const int32_t a = f[i], b = f[i + 1], c = f[i + 2], ab = mid(a, b), bc = mid(b, c), ca = mid(c, a);
                    next.insert(next.end(), {a, ab, ca, b, bc, ab, c, ca, bc, ab, bc, ca});
                }
                f = std::move(next);
            }
            std::vector<Float3> uv(f.size());
            for (size_t i = 0; i < f.size(); i += 3)
            {
                float u[3];
                for (int k = 0; k < 3; ++k)
                {
                    const Float3& q = p[f[i + k]];
                    u[k] = std::atan2(q.z, q.x) / (2 * kPi) + 0.5f;
                    uv[i + k] = {0, std::acos(std::clamp(q.y, -1.0f, 1.0f)) / kPi, 0};
                }
                for (int k = 0; k < 3; ++k) // 経度の継ぎ目をまたぐ三角形
                    uv[i + k].x = (std::max)({u[0], u[1], u[2]}) - u[k] > 0.5f ? u[k] + 1 : u[k];
            }
            for (auto& v : p)
                v = v * radius;
            Mesh m = Mesh::FromTriangles(std::move(p), std::move(f));
            m.Attributes.Set("uv", Domain::Corner, std::move(uv));
            m.SmoothShade = true;
            GeometrySet g;
            g.Set(std::move(m));
            return g;
        }

        // 面を中点で 4 分割する。smooth なら Catmull–Clark
        Mesh Subdivide(const Mesh& in, bool smooth)
        {
            const auto& topo = in.Topo();
            const auto& p = in.Positions.Get();
            const size_t nv = in.VertexCount(), ne = topo.Edges.size(), nf = in.FaceCount(), nc = in.CornerCount();
            std::vector<Float3> positions(nv + ne + nf);
            for (size_t f = 0; f < nf; ++f)
                positions[nv + ne + f] = in.FaceCenter(f);
            std::vector<int32_t> edgeFaces(ne);
            std::vector<Float3> edgeFaceSum(ne);
            for (size_t c = 0; c < nc; ++c)
                ++edgeFaces[topo.CornerEdges[c]], edgeFaceSum[topo.CornerEdges[c]] += positions[nv + ne + topo.CornerFaces[c]];
            for (size_t e = 0; e < ne; ++e)
            {
                const Float3 middle = (p[topo.Edges[e].A] + p[topo.Edges[e].B]) * 0.5f;
                positions[nv + e] = smooth && edgeFaces[e] == 2 ? middle * 0.5f + edgeFaceSum[e] * 0.25f : middle;
            }
            for (size_t v = 0; v < nv; ++v)
                positions[v] = p[v];
            if (smooth)
            {
                std::vector<Float3> faceSum(nv), edgeSum(nv), borderSum(nv);
                std::vector<int32_t> faces(nv), edges(nv), border(nv);
                for (size_t c = 0; c < nc; ++c)
                    faceSum[in.CornerVerts[c]] += positions[nv + ne + topo.CornerFaces[c]], ++faces[in.CornerVerts[c]];
                for (size_t e = 0; e < ne; ++e)
                    for (int32_t v : {topo.Edges[e].A, topo.Edges[e].B})
                    {
                        const Float3 middle = (p[topo.Edges[e].A] + p[topo.Edges[e].B]) * 0.5f;
                        edgeSum[v] += middle, ++edges[v];
                        if (edgeFaces[e] != 2)
                            borderSum[v] += middle, ++border[v];
                    }
                for (size_t v = 0; v < nv; ++v)
                    if (border[v] == 2)
                        positions[v] = p[v] * 0.5f + borderSum[v] * 0.25f;
                    else if (border[v] == 0 && faces[v] >= 3 && faces[v] == edges[v])
                    {
                        const float n = float(faces[v]);
                        positions[v] = (faceSum[v] / n + edgeSum[v] / n * 2.0f + p[v] * (n - 3)) / n;
                    }
            }
            std::vector<int32_t> corners(nc * 4), offsets(nc + 1);
            std::vector<int32_t> next(nc), previous(nc);
            for (size_t f = 0; f < nf; ++f)
                for (int32_t c = in.FaceOffsets[f]; c < in.FaceOffsets[f + 1]; ++c)
                    next[c] = c + 1 < in.FaceOffsets[f + 1] ? c + 1 : in.FaceOffsets[f], previous[c] = c > in.FaceOffsets[f] ? c - 1 : in.FaceOffsets[f + 1] - 1;
            for (size_t c = 0; c < nc; ++c)
            {
                corners[c * 4] = in.CornerVerts[c];
                corners[c * 4 + 1] = static_cast<int32_t>(nv) + topo.CornerEdges[c];
                corners[c * 4 + 2] = static_cast<int32_t>(nv + ne) + topo.CornerFaces[c];
                corners[c * 4 + 3] = static_cast<int32_t>(nv) + topo.CornerEdges[previous[c]];
                offsets[c + 1] = static_cast<int32_t>(c * 4 + 4);
            }
            Mesh out;
            for (const auto& a : in.Attributes.All())
            {
                if (a.On == Domain::Face)
                    out.Attributes.Set(a.Name, a.On, Gather(*a.Data, topo.CornerFaces));
                else if (a.On == Domain::Point)
                {
                    GArray joined = *a.Data;
                    const GArray e = AdaptDomain(in, *a.Data, Domain::Point, Domain::Edge), f = AdaptDomain(in, *a.Data, Domain::Point, Domain::Face);
                    std::visit([&](auto& d) {
                        using A = std::decay_t<decltype(d)>;
                        d.insert(d.end(), std::get<A>(e).begin(), std::get<A>(e).end());
                        d.insert(d.end(), std::get<A>(f).begin(), std::get<A>(f).end());
                    }, joined);
                    out.Attributes.Set(a.Name, a.On, std::move(joined));
                }
                else if (a.On == Domain::Corner)
                {
                    const GArray face = AdaptDomain(in, *a.Data, Domain::Corner, Domain::Face);
                    GArray data = MakeArray(a.Type(), nc * 4);
                    std::visit([&](auto& d) {
                        using A = std::decay_t<decltype(d)>;
                        const A &s = std::get<A>(*a.Data), &f = std::get<A>(face);
                        for (size_t c = 0; c < nc; ++c)
                        {
                            d[c * 4] = s[c], d[c * 4 + 2] = f[topo.CornerFaces[c]];
                            if constexpr (std::is_same_v<A, std::vector<Float3>> || std::is_same_v<A, std::vector<Float4>> || std::is_same_v<A, std::vector<float>>)
                                d[c * 4 + 1] = (s[c] + s[next[c]]) * 0.5f, d[c * 4 + 3] = (s[c] + s[previous[c]]) * 0.5f;
                            else
                                d[c * 4 + 1] = d[c * 4 + 3] = s[c];
                        }
                    }, data);
                    out.Attributes.Set(a.Name, a.On, std::move(data));
                }
            }
            out.Positions.Set(std::move(positions)), out.CornerVerts.Set(std::move(corners)), out.FaceOffsets.Set(std::move(offsets));
            out.SmoothShade = in.SmoothShade || smooth;
            return out;
        }

        Mesh Extrude(const Mesh& in, const std::vector<uint8_t>& selected, const std::vector<Float3>& offset, bool individual)
        {
            const auto& topo = in.Topo();
            const size_t nv = in.VertexCount(), nf = in.FaceCount();
            MeshRebuild r;
            std::vector<uint8_t> top, side;
            std::vector<int32_t> edgeSelected(topo.Edges.size()), usedOutside(nv);
            std::vector<Float3> vertexOffset(nv);
            std::vector<int32_t> count(nv);
            for (size_t f = 0; f < nf; ++f)
                for (int32_t c = in.FaceOffsets[f]; c < in.FaceOffsets[f + 1]; ++c)
                    if (selected[f])
                        ++edgeSelected[topo.CornerEdges[c]], vertexOffset[in.CornerVerts[c]] += offset[f], ++count[in.CornerVerts[c]];
                    else
                        usedOutside[in.CornerVerts[c]] = 1;
            // 境界の辺に付く頂点は元の位置にも残す
            for (size_t e = 0; e < topo.Edges.size(); ++e)
                if (individual ? edgeSelected[e] > 0 : edgeSelected[e] == 1)
                    usedOutside[topo.Edges[e].A] = usedOutside[topo.Edges[e].B] = 1;
            std::vector<int32_t> base(nv, -1), lifted(nv, -1);
            for (size_t v = 0; v < nv; ++v)
                if (usedOutside[v] || count[v] == 0)
                    base[v] = static_cast<int32_t>(r.Positions.size()), r.Positions.push_back(in.Positions[v]), r.VertexSource.push_back(static_cast<int32_t>(v));
            if (!individual)
                for (size_t v = 0; v < nv; ++v)
                    if (count[v])
                        lifted[v] = static_cast<int32_t>(r.Positions.size()), r.Positions.push_back(in.Positions[v] + vertexOffset[v] / float(count[v])), r.VertexSource.push_back(static_cast<int32_t>(v));
            for (size_t f = 0; f < nf; ++f)
            {
                const int32_t b = in.FaceOffsets[f], e = in.FaceOffsets[f + 1];
                if (individual && selected[f])
                    for (int32_t c = b; c < e; ++c)
                        lifted[in.CornerVerts[c]] = static_cast<int32_t>(r.Positions.size()), r.Positions.push_back(in.Positions[in.CornerVerts[c]] + offset[f]), r.VertexSource.push_back(in.CornerVerts[c]);
                for (int32_t c = b; c < e; ++c)
                    r.Corners.push_back(selected[f] ? lifted[in.CornerVerts[c]] : base[in.CornerVerts[c]]), r.CornerSource.push_back(c);
                r.EndFace(static_cast<int32_t>(f)), top.push_back(selected[f]), side.push_back(0);
                if (!selected[f])
                    continue;
                for (int32_t c = b; c < e; ++c)
                {
                    if (!individual && edgeSelected[topo.CornerEdges[c]] != 1)
                        continue;
                    const int32_t n = c + 1 < e ? c + 1 : b, va = in.CornerVerts[c], vb = in.CornerVerts[n];
                    for (const auto& [v, source] : {std::pair{base[va], c}, {base[vb], n}, {lifted[vb], n}, {lifted[va], c}})
                        r.Corners.push_back(v), r.CornerSource.push_back(source);
                    r.EndFace(static_cast<int32_t>(f)), top.push_back(0), side.push_back(1);
                }
            }
            Mesh out = r.Finish(in);
            out.Attributes.Set(".top", Domain::Face, std::move(top)), out.Attributes.Set(".side", Domain::Face, std::move(side));
            return out;
        }

        Mesh MergeByDistance(const Mesh& in, const std::vector<uint8_t>& selected, float distance)
        {
            const auto& p = in.Positions.Get();
            std::vector<int32_t> target(p.size());
            std::iota(target.begin(), target.end(), 0);
            const PointGrid grid(p, (std::max)(distance, 1e-6f));
            for (size_t i = 0; i < p.size(); ++i)
            {
                if (!selected[i] || target[i] != static_cast<int32_t>(i))
                    continue;
                grid.Visit(p[i], distance, [&](int32_t j, float) {
                    if (j > static_cast<int32_t>(i) && selected[j] && target[j] == j)
                        target[j] = static_cast<int32_t>(i);
                });
            }
            MeshRebuild r;
            std::vector<int32_t> compact(p.size(), -1);
            for (size_t i = 0; i < p.size(); ++i)
                if (target[i] == static_cast<int32_t>(i))
                    compact[i] = static_cast<int32_t>(r.Positions.size()), r.Positions.push_back(p[i]), r.VertexSource.push_back(static_cast<int32_t>(i));
            for (size_t f = 0; f < in.FaceCount(); ++f)
            {
                const size_t begin = r.Corners.size();
                for (int32_t c = in.FaceOffsets[f]; c < in.FaceOffsets[f + 1]; ++c)
                {
                    const int32_t v = compact[target[in.CornerVerts[c]]];
                    if (std::find(r.Corners.begin() + begin, r.Corners.end(), v) == r.Corners.end())
                        r.Corners.push_back(v), r.CornerSource.push_back(c);
                }
                if (r.Corners.size() - begin < 3) // つぶれた面は消す
                    r.Corners.resize(begin), r.CornerSource.resize(begin);
                else
                    r.EndFace(static_cast<int32_t>(f));
            }
            return r.Finish(in);
        }

        constexpr Domain kSelectDomains[] = {Domain::Point, Domain::Face, Domain::Instance, Domain::Spline};

        // keepSelected の側だけを残す
        GeometrySet Filter(const GeometrySet& in, Domain domain, const FieldPtr& selection, bool keepSelected)
        {
            GeometrySet g = in;
            const auto mask = [&](const FieldContext& context) {
                auto m = EvaluateMask(context, selection);
                for (auto& v : m)
                    v = (v != 0) == keepSelected;
                return m;
            };
            if (g.MeshData && domain == Domain::Point)
                g.Set(FilterMeshVertices(*in.MeshData, mask(FieldContext::On(*in.MeshData, Domain::Point))));
            if (g.MeshData && domain == Domain::Face)
                g.Set(FilterMeshFaces(*in.MeshData, mask(FieldContext::On(*in.MeshData, Domain::Face))));
            if (g.Points && domain == Domain::Point)
                g.Set(FilterPoints(*in.Points, mask(FieldContext::On(*in.Points))));
            if (g.InstanceData && domain == Domain::Instance)
                g.Set(FilterInstances(*in.InstanceData, mask(FieldContext::On(*in.InstanceData))));
            if (g.CurveData && domain == Domain::Spline)
            {
                const Curves& c = *in.CurveData;
                const auto keep = mask(FieldContext::On(c, Domain::Spline));
                Curves out;
                std::vector<Float3> positions;
                std::vector<int32_t> offsets{0}, points, splines;
                std::vector<uint8_t> cyclic;
                for (size_t s = 0; s < c.SplineCount(); ++s)
                {
                    if (!keep[s])
                        continue;
                    for (int32_t i = c.SplineOffsets[s]; i < c.SplineOffsets[s + 1]; ++i)
                        positions.push_back(c.Positions[i]), points.push_back(i);
                    offsets.push_back(static_cast<int32_t>(positions.size())), cyclic.push_back(c.Cyclic[s]), splines.push_back(static_cast<int32_t>(s));
                }
                for (const auto& a : c.Attributes.All())
                    out.Attributes.Set(a.Name, a.On, Gather(*a.Data, a.On == Domain::Point ? points : splines));
                out.Positions.Set(std::move(positions)), out.SplineOffsets.Set(std::move(offsets)), out.Cyclic.Set(std::move(cyclic));
                g.Set(std::move(out));
            }
            return g;
        }
    }

    void SetPositions(GeometrySet& g, const FieldPtr& selection, const FieldPtr& position, const FieldPtr& offset)
    {
        const auto compute = [&](const FieldContext& context, std::vector<Float3> current) {
            auto r = Evaluate(context, {Fields::Convert(selection, SocketType::Bool), Fields::Convert(position, SocketType::Vector), Fields::Convert(offset, SocketType::Vector)});
            const auto& mask = std::get<std::vector<uint8_t>>(r[0]);
            const auto &p = std::get<std::vector<Float3>>(r[1]), &o = std::get<std::vector<Float3>>(r[2]);
            for (size_t i = 0; i < current.size(); ++i)
                if (const Float3 v = p[i] + o[i]; mask[i] && IsFinite(v))
                    current[i] = v;
            return current;
        };
        if (g.MeshData && g.MeshData->VertexCount())
        {
            auto p = compute(FieldContext::On(*g.MeshData, Domain::Point), g.MeshData->Positions.Get());
            Mesh& m = g.WriteMesh();
            m.Positions.Set(std::move(p)), m.InvalidateNormals();
        }
        if (g.Points)
        {
            auto p = compute(FieldContext::On(*g.Points), g.Points->Positions.Get());
            g.WritePoints().Positions.Set(std::move(p));
        }
        if (g.CurveData)
        {
            auto p = compute(FieldContext::On(*g.CurveData, Domain::Point), g.CurveData->Positions.Get());
            g.WriteCurves().Positions.Set(std::move(p));
        }
        if (g.InstanceData)
        {
            const FieldContext context = FieldContext::On(*g.InstanceData);
            const auto p = compute(context, context.Positions());
            auto& t = g.WriteInstances().Transforms.Write();
            for (size_t i = 0; i < t.size(); ++i)
                t[i].m[3][0] = p[i].x, t[i].m[3][1] = p[i].y, t[i].m[3][2] = p[i].z;
        }
    }

    void RegisterMeshNodes(std::vector<NodeDesc>& list)
    {
        const char* const primitive = "Mesh Primitive";
        const char* const process = "Geometry";

        NodeBuilder(list, "mesh_cube", "Cube", primitive, "直方体", "箱 box 立方体")
            .VecIn("size", "Size", Float3(1.0f), SocketUse::Single, 0, 1e5f)
            .IntIn("vx", "Vertices X", 2, 2, 512).IntIn("vy", "Vertices Y", 2, 2, 512).IntIn("vz", "Vertices Z", 2, 2, 512)
            .GeoOut("mesh", "Mesh", SocketType::Mesh)
            .Run([](ExecContext& c) { c.Set("mesh", MakeCube(c.Vec("size"), c.Int("vx"), c.Int("vy"), c.Int("vz"))); });
        NodeBuilder(list, "mesh_sphere", "UV Sphere", primitive, "緯度・経度で分割した球", "球 sphere uv")
            .FloatIn("radius", "Radius", 0.5f, 0, 1e5f).IntIn("segments", "Segments", 32, 3, 1024).IntIn("rings", "Rings", 16, 2, 1024)
            .GeoOut("mesh", "Mesh", SocketType::Mesh)
            .Run([](ExecContext& c) {
                const int rings = std::clamp(c.Int("rings"), 2, 1024);
                const float r = c.Float("radius");
                std::vector<Float2> profile;
                for (int i = 0; i <= rings; ++i)
                {
                    const float a = kPi * float(i) / float(rings);
                    profile.push_back({i == 0 || i == rings ? 0 : r * std::sin(a), -r * std::cos(a)});
                }
                c.Set("mesh", Revolve(profile, std::clamp(c.Int("segments"), 3, 1024), true));
            });
        NodeBuilder(list, "mesh_icosphere", "Icosphere", primitive, "ほぼ均等な三角形の球。惑星の土台に向きます", "球 sphere ico 正二十面体")
            .FloatIn("radius", "Radius", 0.5f, 0, 1e5f).IntIn("subdivisions", "Subdivisions", 3, 0, 9)
            .GeoOut("mesh", "Mesh", SocketType::Mesh)
            .Run([](ExecContext& c) { c.Set("mesh", MakeIcosphere(c.Float("radius"), c.Int("subdivisions"))); });
        NodeBuilder(list, "mesh_cylinder", "Cylinder", primitive, "円柱", "円柱 柱 pillar column")
            .FloatIn("radius", "Radius", 0.5f, 0, 1e5f).FloatIn("height", "Height", 1, 0, 1e5f).IntIn("segments", "Segments", 32, 3, 1024).IntIn("rings", "Side Segments", 1, 1, 512).BoolIn("caps", "Caps", true)
            .GeoOut("mesh", "Mesh", SocketType::Mesh)
            .Run([](ExecContext& c) { c.Set("mesh", MakeCylinder(c.Float("radius"), c.Float("radius"), c.Float("height"), c.Int("segments"), c.Int("rings"), c.Bool("caps"))); });
        NodeBuilder(list, "mesh_cone", "Cone", primitive, "円錐。上の半径を与えると円錐台になります", "円錐 cone tree")
            .FloatIn("radius_bottom", "Radius Bottom", 0.5f, 0, 1e5f).FloatIn("radius_top", "Radius Top", 0, 0, 1e5f).FloatIn("height", "Height", 1, 0, 1e5f).IntIn("segments", "Segments", 32, 3, 1024).IntIn("rings", "Side Segments", 1, 1, 512)
            .GeoOut("mesh", "Mesh", SocketType::Mesh)
            .Run([](ExecContext& c) { c.Set("mesh", MakeCylinder(c.Float("radius_bottom"), c.Float("radius_top"), c.Float("height"), c.Int("segments"), c.Int("rings"), true)); });
        NodeBuilder(list, "mesh_torus", "Torus", primitive, "ドーナツ形", "輪 リング ring donut")
            .FloatIn("major", "Major Radius", 0.5f, 0, 1e5f).FloatIn("minor", "Minor Radius", 0.15f, 0, 1e5f).IntIn("major_segments", "Major Segments", 48, 3, 1024).IntIn("minor_segments", "Minor Segments", 16, 3, 512)
            .GeoOut("mesh", "Mesh", SocketType::Mesh)
            .Run([](ExecContext& c) {
                const int n = std::clamp(c.Int("major_segments"), 3, 1024), m = std::clamp(c.Int("minor_segments"), 3, 512);
                Builder b;
                for (int i = 0; i < n; ++i)
                    for (int j = 0; j < m; ++j)
                    {
                        const float u = 2 * kPi * float(i) / float(n), v = 2 * kPi * float(j) / float(m), r = c.Float("major") + c.Float("minor") * std::cos(v);
                        b.Vertex({r * std::cos(u), c.Float("minor") * std::sin(v), r * std::sin(u)});
                    }
                for (int i = 0; i < n; ++i)
                    for (int j = 0; j < m; ++j)
                    {
                        const int i1 = (i + 1) % n, j1 = (j + 1) % m;
                        const float u0 = float(i) / float(n), u1 = float(i + 1) / float(n), v0 = float(j) / float(m), v1 = float(j + 1) / float(m);
                        b.Face({{i * m + j, {u0, v0}}, {i * m + j1, {u0, v1}}, {i1 * m + j1, {u1, v1}}, {i1 * m + j, {u1, v0}}});
                    }
                c.Set("mesh", b.Finish(true));
            });
        NodeBuilder(list, "mesh_grid", "Grid", primitive, "分割した平面。地形の土台に使います", "格子 平面 地形 terrain plane")
            .FloatIn("size_x", "Size X", 1, 0, 1e6f).FloatIn("size_z", "Size Z", 1, 0, 1e6f).IntIn("vx", "Vertices X", 33, 2, 4096).IntIn("vz", "Vertices Z", 33, 2, 4096)
            .GeoOut("mesh", "Mesh", SocketType::Mesh)
            .Run([](ExecContext& c) {
                if (CheckBudget(c, size_t(c.Int("vx")) * size_t(c.Int("vz")) * 2, c.Settings.MaxTriangles, "三角形数"))
                    c.Set("mesh", MakeGrid(c.Float("size_x"), c.Float("size_z"), c.Int("vx"), c.Int("vz")));
            });
        NodeBuilder(list, "mesh_plane", "Plane", primitive, "分割の無い四角形", "平面 quad floor 床")
            .FloatIn("size_x", "Size X", 1, 0, 1e6f).FloatIn("size_z", "Size Z", 1, 0, 1e6f)
            .GeoOut("mesh", "Mesh", SocketType::Mesh)
            .Run([](ExecContext& c) { c.Set("mesh", MakeGrid(c.Float("size_x"), c.Float("size_z"), 2, 2)); });
        NodeBuilder(list, "mesh_circle", "Circle", primitive, "円板", "円 disk")
            .FloatIn("radius", "Radius", 0.5f, 0, 1e5f).IntIn("segments", "Segments", 32, 3, 2048)
            .GeoOut("mesh", "Mesh", SocketType::Mesh)
            .Run([](ExecContext& c) {
                Builder b;
                const int n = std::clamp(c.Int("segments"), 3, 2048);
                std::vector<int32_t> ring;
                for (int i = 0; i < n; ++i)
                {
                    const float a = 2 * kPi * float(i) / float(n);
                    ring.push_back(b.Vertex({c.Float("radius") * std::cos(a), 0, c.Float("radius") * std::sin(a)}));
                }
                Cap(b, ring, true);
                c.Set("mesh", b.Finish(false));
            });
        NodeBuilder(list, "mesh_capsule", "Capsule", primitive, "両端が半球の円柱", "カプセル")
            .FloatIn("radius", "Radius", 0.25f, 0, 1e5f).FloatIn("height", "Height", 1, 0, 1e5f).IntIn("segments", "Segments", 32, 3, 1024).IntIn("rings", "Cap Rings", 8, 1, 256)
            .GeoOut("mesh", "Mesh", SocketType::Mesh)
            .Run([](ExecContext& c) {
                const float r = c.Float("radius"), half = (std::max)(c.Float("height") * 0.5f - r, 0.0f);
                const int rings = std::clamp(c.Int("rings"), 1, 256);
                std::vector<Float2> profile;
                for (int i = 0; i <= rings; ++i)
                {
                    const float a = kPi * 0.5f * float(i) / float(rings);
                    profile.push_back({i ? r * std::sin(a) : 0, -half - r * std::cos(a)});
                }
                for (int i = half > 0 ? 0 : 1; i <= rings; ++i)
                {
                    const float a = kPi * 0.5f * float(i) / float(rings);
                    profile.push_back({i < rings ? r * std::cos(a) : 0, half + r * std::sin(a)});
                }
                c.Set("mesh", Revolve(profile, std::clamp(c.Int("segments"), 3, 1024), true));
            });

        // ---- 加工
        NodeBuilder(list, "transform_geometry", "Transform Geometry", process, "形状全体を移動・回転・拡大します", "移動 回転 拡大 move rotate scale")
            .GeoIn().VecIn("translation", "Translation", {}).VecIn("rotation", "Rotation", {}).AsAngle().VecIn("scale", "Scale", Float3(1.0f)).GeoOut()
            .Run([](ExecContext& c) { c.Set("geometry", Transformed(c.Geometry(), Matrix::Compose(c.Vec("translation"), c.Vec("rotation"), c.Vec("scale")))); });
        NodeBuilder(list, "join_geometry", "Join Geometry", process, "複数の形状を 1 つにまとめます。入力には何本でもつなげます", "結合 合成 merge combine")
            .GeoIn().Multi().GeoOut()
            .Run([](ExecContext& c) { c.Set("geometry", Join(c.Geometries("geometry"))); });
        NodeBuilder(list, "separate_geometry", "Separate Geometry", process, "選択した部分と、それ以外に分けます", "分離 split")
            .GeoIn().Selection().Enum("domain", "ドメイン", {"Point", "Face", "Instance", "Spline"})
            .GeoOut("selected", "Selection").GeoOut("inverted", "Inverted")
            .Run([](ExecContext& c) {
                const auto g = c.Geometry();
                const Domain d = kSelectDomains[std::clamp(c.Enum("domain"), 0, 3)];
                c.Set("selected", Filter(g, d, c.Field("selection"), true)), c.Set("inverted", Filter(g, d, c.Field("selection"), false));
            });
        NodeBuilder(list, "delete_geometry", "Delete Geometry", process, "選択した部分を消します", "削除 remove")
            .GeoIn().Selection().Enum("domain", "ドメイン", {"Point", "Face", "Instance", "Spline"}).GeoOut()
            .Run([](ExecContext& c) { c.Set("geometry", Filter(c.Geometry(), kSelectDomains[std::clamp(c.Enum("domain"), 0, 3)], c.Field("selection"), false)); });
        NodeBuilder(list, "merge_by_distance", "Merge by Distance", process, "近い頂点を 1 つにまとめます", "溶接 weld remove doubles")
            .GeoIn().Selection().FloatIn("distance", "Distance", 0.001f, 0, 1000).GeoOut()
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry();
                if (RequireMesh(c, g))
                    g.Set(MergeByDistance(*g.MeshData, EvaluateMask(FieldContext::On(*g.MeshData, Domain::Point), c.Field("selection")), c.Float("distance")));
                c.Set("geometry", std::move(g));
            });
        NodeBuilder(list, "extrude_mesh", "Extrude Mesh", process, "面を押し出します", "押し出し extrude 壁")
            .GeoIn("geometry", "Mesh", SocketType::Mesh).Selection().In("offset", "Offset", SocketType::Vector, kField).Implicit("Normal").FloatIn("scale", "Offset Scale", 0.2f, -1e4f, 1e4f, kField)
            .Flag("individual", "面ごとに押し出す", false)
            .GeoOut("geometry", "Mesh", SocketType::Mesh).Out("top", "Top", SocketType::Bool, SocketUse::Source).Out("side", "Side", SocketType::Bool, SocketUse::Source)
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry();
                if (RequireMesh(c, g))
                {
                    const FieldContext context = FieldContext::On(*g.MeshData, Domain::Face);
                    auto offset = EvaluateAs<Float3>(context, Fields::Mul(Fields::Convert(c.Field("offset"), SocketType::Vector), Fields::Convert(c.Field("scale"), SocketType::Vector)));
                    g.Set(Extrude(*g.MeshData, EvaluateMask(context, c.Field("selection")), offset, c.Flag("individual")));
                }
                c.Set("geometry", std::move(g));
                c.Set("top", Fields::Attribute(".top", SocketType::Bool)), c.Set("side", Fields::Attribute(".side", SocketType::Bool));
            });
        NodeBuilder(list, "subdivide_mesh", "Subdivide Mesh", process, "面を細かく分けます。Smooth で丸みを付けます（Catmull–Clark）", "細分化 subdivision catmull clark")
            .GeoIn("geometry", "Mesh", SocketType::Mesh).IntIn("level", "Level", 1, 0, 6).Flag("smooth", "Smooth", false).GeoOut("geometry", "Mesh", SocketType::Mesh)
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry();
                if (RequireMesh(c, g))
                {
                    const int level = std::clamp(c.Int("level"), 0, 6);
                    if (level && !CheckBudget(c, (g.MeshData->CornerCount() << (2 * (level - 1))) * 2, c.Settings.MaxTriangles, "三角形数"))
                        return;
                    for (int i = 0; i < level && !c.Cancelled(); ++i)
                        g.Set(Subdivide(*g.MeshData, c.Flag("smooth")));
                }
                c.Set("geometry", std::move(g));
            });
        NodeBuilder(list, "triangulate", "Triangulate", process, "すべての面を三角形にします", "三角形化")
            .GeoIn("geometry", "Mesh", SocketType::Mesh).GeoOut("geometry", "Mesh", SocketType::Mesh)
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry();
                if (RequireMesh(c, g))
                    g.Set(Triangulated(*g.MeshData));
                c.Set("geometry", std::move(g));
            });
        NodeBuilder(list, "set_position", "Set Position", process, "頂点・点・インスタンスの位置を変えます。変形の基本になるノードです", "位置 変形 move offset deform")
            .GeoIn().Selection().PositionIn("position", "Position").VecIn("offset", "Offset", {}, kField).GeoOut().Gpu()
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry();
                SetPositions(g, c.Field("selection"), c.Field("position"), c.Field("offset"));
                c.Set("geometry", std::move(g));
            });
        NodeBuilder(list, "displacement", "Displacement", process, "法線の方向へ押し出します。ノイズをつなぐと表面に凹凸が付きます", "変位 displace 凹凸 height")
            .GeoIn().Selection().FloatIn("height", "Height", 0, -1e5f, 1e5f, kField).FloatIn("midlevel", "Midlevel", 0.5f, -1e5f, 1e5f).FloatIn("scale", "Scale", 1, -1e5f, 1e5f, kField).GeoOut().Gpu()
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry();
                const FieldPtr h = Fields::Mul(Fields::Op(GEO_OP_SUB, SocketType::Float, {c.Field("height"), c.Field("midlevel")}), c.Field("scale"));
                SetPositions(g, c.Field("selection"), Fields::Position(), Fields::Mul(Fields::Normal(), Fields::Convert(h, SocketType::Vector)));
                c.Set("geometry", std::move(g));
            });
        NodeBuilder(list, "set_normal", "Set Normal", process, "陰影の付き方（面ごと / なめらか）か、法線そのものを指定します", "法線 shade smooth flat")
            .GeoIn().Enum("mode", "モード", {"Smooth", "Flat", "Custom"}).In("normal", "Normal", SocketType::Vector, kField).Implicit("Normal").GeoOut()
            .Refine([](const Document&, const NodeData& n, NodeSockets& s) { if (n.Number("mode") != 2) s.Inputs.pop_back(); })
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry();
                if (g.MeshData)
                {
                    std::vector<Float3> custom;
                    if (c.Enum("mode") == 2)
                        for (auto& v : custom = EvaluateAs<Float3>(FieldContext::On(*g.MeshData, Domain::Point), c.Field("normal")))
                            v = Normalize(v);
                    Mesh& m = g.WriteMesh();
                    m.SmoothShade = c.Enum("mode") != 1;
                    if (custom.empty())
                        m.Attributes.Remove("normal");
                    else
                        m.Attributes.Set("normal", Domain::Point, std::move(custom));
                }
                c.Set("geometry", std::move(g));
            });
        NodeBuilder(list, "smooth_geometry", "Smooth Geometry", process, "頂点を隣の平均へ近づけてなめらかにします", "平滑化 relax laplacian")
            .GeoIn("geometry", "Mesh", SocketType::Mesh).IntIn("iterations", "Iterations", 5, 0, 200).FloatIn("factor", "Factor", 0.5f, 0, 1, kField).Flag("volume", "体積を保つ", false).GeoOut("geometry", "Mesh", SocketType::Mesh)
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry();
                if (RequireMesh(c, g))
                {
                    const auto factor = EvaluateAs<float>(FieldContext::On(*g.MeshData, Domain::Point), c.Field("factor"));
                    const auto& edges = g.MeshData->Topo().Edges;
                    auto p = g.MeshData->Positions.Get();
                    std::vector<int32_t> degree(p.size());
                    for (const auto& e : edges)
                        ++degree[e.A], ++degree[e.B];
                    const auto pass = [&](float scale) {
                        std::vector<Float3> sum(p.size());
                        for (const auto& e : edges)
                            sum[e.A] += p[e.B], sum[e.B] += p[e.A];
                        for (size_t i = 0; i < p.size(); ++i)
                            if (degree[i])
                                p[i] = Lerp(p[i], sum[i] / float(degree[i]), factor[i] * scale);
                    };
                    for (int i = 0; i < std::clamp(c.Int("iterations"), 0, 200) && !c.Cancelled(); ++i)
                    {
                        pass(1);
                        if (c.Flag("volume")) // 縮んだ分を戻す（Taubin の λ|μ 法）
                            pass(-1.04f);
                    }
                    Mesh& m = g.WriteMesh();
                    m.Positions.Set(std::move(p)), m.InvalidateNormals();
                }
                c.Set("geometry", std::move(g));
            });
        NodeBuilder(list, "remesh", "Remesh", process, "ボクセルを経由して、均一な面のメッシュに作り直します。閉じた形状向けです", "リメッシュ voxel retopology")
            .GeoIn("geometry", "Mesh", SocketType::Mesh).FloatIn("voxel_size", "Voxel Size", 0.05f, 0.001f, 100).Flag("sharp", "角を残す", false).GeoOut("geometry", "Mesh", SocketType::Mesh)
            .Run([](ExecContext& c) {
                GeometrySet g = c.Geometry();
                if (RequireMesh(c, g) && g.MeshData->FaceCount())
                {
                    float actual = 0;
                    const auto grid = std::make_shared<const Volume>(MeshToDistance(*g.MeshData, c.Float("voxel_size"), 0, actual));
                    if (actual > c.Float("voxel_size") * 1.001f)
                        c.Warn("解像度の上限のため Voxel Size を " + std::to_string(actual) + " に広げました");
                    SurfaceSettings s;
                    s.VoxelSize = actual, s.Sharp = c.Flag("sharp"), s.StepScale = 0.8f;
                    g.Set(ExtractSurface(CompileSdf(SdfNode::FromGrid(grid)), grid->Box(), s, actual));
                }
                c.Set("geometry", std::move(g));
            });
        NodeBuilder(list, "mesh_boolean", "Mesh Boolean", process, "2 つの閉じたメッシュの和・差・積。ボクセルを経由するので、穴や重なりがあっても壊れません（面は作り直され、UV は失われます）", "ブーリアン 差 和 積 union difference intersect cut")
            .Enum("operation", "演算", {"Union", "Difference", "Intersect"}, 1)
            .GeoIn("a", "Mesh A", SocketType::Mesh).GeoIn("b", "Mesh B", SocketType::Mesh).FloatIn("voxel_size", "Voxel Size", 0.05f, 0.001f, 100).FloatIn("smooth", "Smoothness", 0, 0, 100)
            .GeoOut("mesh", "Mesh", SocketType::Mesh)
            .Run([](ExecContext& c) {
                const auto a = c.SharedGeometry("a"), b = c.SharedGeometry("b");
                const int op = c.Enum("operation");
                if (!a->MeshData || !b->MeshData)
                    return c.Set("mesh", a->MeshData || op != 0 ? (op == 2 ? GeometrySet{} : *a) : *b);
                Bounds box = a->MeshData->ComputeBounds();
                const Bounds other = b->MeshData->ComputeBounds();
                if (op == 0)
                    box.Add(other);
                float va = 0, vb = 0;
                const float voxel = c.Float("voxel_size"), smooth = c.Float("smooth");
                const auto ga = std::make_shared<const Volume>(MeshToDistance(*a->MeshData, voxel, smooth, va));
                const auto gb = std::make_shared<const Volume>(MeshToDistance(*b->MeshData, voxel, smooth, vb));
                constexpr SdfNode::Op ops[] = {SdfNode::Op::Union, SdfNode::Op::Subtract, SdfNode::Op::Intersect};
                SurfaceSettings s;
                s.VoxelSize = (std::max)(va, vb), s.Sharp = smooth <= 0, s.StepScale = 0.8f;
                if (s.VoxelSize > voxel * 1.001f)
                    c.Warn("解像度の上限のため Voxel Size を " + std::to_string(s.VoxelSize) + " に広げました");
                float actual = 0;
                GeometrySet g = *a;
                g.Set(ExtractSurface(CompileSdf(SdfNode::Combine(ops[std::clamp(op, 0, 2)], SdfNode::FromGrid(ga), SdfNode::FromGrid(gb), smooth)), box.Expanded(s.VoxelSize + smooth * 0.25f), s, actual));
                c.Set("mesh", std::move(g));
            });
    }
}
