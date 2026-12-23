#include "geometryset.h"
#include "geometrysdf.h"
#include "geoparallel.h"
#include <atomic>
#include <mutex>
#include <numeric>
#include <unordered_map>

namespace GeoNodes
{
    namespace
    {
        // 派生データを作るときの排他。評価スレッドとエディターが同じ Mesh を同時に参照しても 1 回だけ作る
        std::mutex g_DerivedLock;

        void RemapMaterials(Mesh& mesh, const std::vector<int32_t>& remap)
        {
            const Attribute* index = mesh.Attributes.Find("material_index");
            std::vector<int32_t> values(mesh.FaceCount(), 0);
            if (index && index->On == Domain::Face)
                values = ConvertTo<int32_t>(GArray(*index->Data));
            for (int32_t& v : values)
                v = v >= 0 && v < static_cast<int32_t>(remap.size()) ? remap[v] : 0;
            mesh.Attributes.Set("material_index", Domain::Face, std::move(values));
        }
    }

    // ============================================================ AttributeSet
    const Attribute* AttributeSet::Find(const std::string& name) const
    {
        for (const auto& a : m_Items)
            if (a.Name == name)
                return &a;
        return nullptr;
    }
    void AttributeSet::Set(const std::string& name, Domain domain, GArray data)
    {
        Set(name, domain, std::make_shared<const GArray>(std::move(data)));
    }
    void AttributeSet::Set(const std::string& name, Domain domain, std::shared_ptr<const GArray> data)
    {
        for (auto& a : m_Items)
            if (a.Name == name)
            {
                a.On = domain, a.Data = std::move(data);
                return;
            }
        m_Items.push_back({name, domain, std::move(data)});
    }
    bool AttributeSet::Remove(const std::string& name)
    {
        const auto old = m_Items.size();
        m_Items.erase(std::remove_if(m_Items.begin(), m_Items.end(), [&](const Attribute& a) { return a.Name == name; }),
                      m_Items.end());
        return m_Items.size() != old;
    }
    size_t AttributeSet::Bytes() const
    {
        size_t n = 0;
        for (const auto& a : m_Items)
            n += ArrayBytes(*a.Data);
        return n;
    }

    // ============================================================ Mesh
    const Mesh::Topology& Mesh::Topo() const
    {
        const std::lock_guard<std::mutex> lock(g_DerivedLock);
        if (m_Topology)
            return *m_Topology;
        auto topo = std::make_shared<Topology>();
        const auto& corners = CornerVerts.Get();
        const auto& offsets = FaceOffsets.Get();
        topo->CornerEdges.resize(corners.size());
        topo->CornerFaces.resize(corners.size());
        // 辺の重複除去は、小さい方の頂点をキーにした連結リスト（ハッシュ表より速く、順序も決定的）
        std::vector<int32_t> head(VertexCount(), -1), next;
        topo->Edges.reserve(corners.size() / 2 + 8);
        next.reserve(corners.size() / 2 + 8);
        for (size_t f = 0; f + 1 < offsets.size(); ++f)
            for (int32_t c = offsets[f]; c < offsets[f + 1]; ++c)
            {
                topo->CornerFaces[c] = static_cast<int32_t>(f);
                const int32_t a = corners[c], b = corners[c + 1 < offsets[f + 1] ? c + 1 : offsets[f]];
                const int32_t lo = (std::min)(a, b), hi = (std::max)(a, b);
                int32_t e = head[lo];
                while (e >= 0 && topo->Edges[e].B != hi)
                    e = next[e];
                if (e < 0)
                {
                    e = static_cast<int32_t>(topo->Edges.size());
                    topo->Edges.push_back({lo, hi});
                    next.push_back(head[lo]);
                    head[lo] = e;
                }
                topo->CornerEdges[c] = e;
            }
        m_Topology = topo;
        return *m_Topology;
    }

    const std::vector<Float3>& Mesh::FaceNormals() const
    {
        {
            const std::lock_guard<std::mutex> lock(g_DerivedLock);
            if (m_FaceNormals)
                return *m_FaceNormals;
        }
        auto normals = std::make_shared<std::vector<Float3>>(FaceCount());
        const auto& p = Positions.Get();
        const auto& corners = CornerVerts.Get();
        const auto& offsets = FaceOffsets.Get();
        ParallelFor(FaceCount(), 8192, [&](size_t begin, size_t end) {
            for (size_t f = begin; f < end; ++f)
            {
                Float3 n; // Newell 法（非平面の多角形でも安定）
                for (int32_t c = offsets[f]; c < offsets[f + 1]; ++c)
                {
                    const Float3 a = p[corners[c]] - p[corners[offsets[f]]];
                    const Float3 b = p[corners[c + 1 < offsets[f + 1] ? c + 1 : offsets[f]]] - p[corners[offsets[f]]];
                    n += Cross(a, b);
                }
                (*normals)[f] = Normalize(n);
            }
        });
        const std::lock_guard<std::mutex> lock(g_DerivedLock);
        if (!m_FaceNormals)
            m_FaceNormals = normals;
        return *m_FaceNormals;
    }

    const std::vector<Float3>& Mesh::VertexNormals() const
    {
        {
            const std::lock_guard<std::mutex> lock(g_DerivedLock);
            if (m_VertexNormals)
                return *m_VertexNormals;
        }
        const auto& faceNormals = FaceNormals();
        auto normals = std::make_shared<std::vector<Float3>>(VertexCount());
        const auto& p = Positions.Get();
        const auto& corners = CornerVerts.Get();
        const auto& offsets = FaceOffsets.Get();
        for (size_t f = 0; f + 1 < offsets.size(); ++f)
        {
            const int32_t begin = offsets[f], end = offsets[f + 1];
            for (int32_t c = begin; c < end; ++c)
            {
                const Float3 o = p[corners[c]];
                const Float3 a = p[corners[c > begin ? c - 1 : end - 1]] - o, b = p[corners[c + 1 < end ? c + 1 : begin]] - o;
                const float len = std::sqrt(Dot(a, a) * Dot(b, b));
                const float angle = len > 1e-20f ? std::acos(std::clamp(Dot(a, b) / len, -1.0f, 1.0f)) : 0;
                (*normals)[corners[c]] += faceNormals[f] * angle;
            }
        }
        for (auto& n : *normals)
            n = Normalize(n);
        const std::lock_guard<std::mutex> lock(g_DerivedLock);
        if (!m_VertexNormals)
            m_VertexNormals = normals;
        return *m_VertexNormals;
    }

    void Mesh::InvalidateTopology()
    {
        m_Topology.reset();
        GridX = GridZ = 0;
        InvalidateNormals();
    }
    void Mesh::InvalidateNormals()
    {
        m_FaceNormals.reset(), m_VertexNormals.reset();
    }

    size_t Mesh::DomainSize(Domain d) const
    {
        switch (d)
        {
            case Domain::Point: return VertexCount();
            case Domain::Edge: return Topo().Edges.size();
            case Domain::Face: return FaceCount();
            case Domain::Corner: return CornerCount();
            default: return 0;
        }
    }

    Float3 Mesh::FaceCenter(size_t f) const
    {
        Float3 s;
        const auto& offsets = FaceOffsets.Get();
        for (int32_t c = offsets[f]; c < offsets[f + 1]; ++c)
            s += Positions[CornerVerts[c]];
        return s / static_cast<float>((std::max)(1, offsets[f + 1] - offsets[f]));
    }

    Bounds Mesh::ComputeBounds() const
    {
        Bounds b;
        for (const auto& p : Positions.Get())
            b.Add(p);
        return b;
    }

    size_t Mesh::Bytes() const
    {
        size_t n = Positions.Bytes() + CornerVerts.Bytes() + FaceOffsets.Bytes() + Attributes.Bytes();
        const std::lock_guard<std::mutex> lock(g_DerivedLock);
        if (m_Topology)
            n += m_Topology->Edges.capacity() * sizeof(Edge) + m_Topology->CornerEdges.capacity() * 8;
        if (m_FaceNormals)
            n += m_FaceNormals->capacity() * sizeof(Float3);
        if (m_VertexNormals)
            n += m_VertexNormals->capacity() * sizeof(Float3);
        return n;
    }

    bool Mesh::Validate(std::string& error) const
    {
        const auto& offsets = FaceOffsets.Get();
        if (!offsets.empty() && (offsets.front() != 0 || offsets.back() != static_cast<int32_t>(CornerCount())))
            return error = "face offsets do not cover the corners", false;
        for (size_t f = 0; f + 1 < offsets.size(); ++f)
            if (offsets[f + 1] - offsets[f] < 3)
                return error = "face " + std::to_string(f) + " has fewer than 3 corners", false;
        for (int32_t v : CornerVerts.Get())
            if (v < 0 || v >= static_cast<int32_t>(VertexCount()))
                return error = "corner refers to a missing vertex", false;
        for (const auto& p : Positions.Get())
            if (!IsFinite(p))
                return error = "non-finite vertex position", false;
        for (const auto& a : Attributes.All())
            if (ArraySize(*a.Data) != DomainSize(a.On))
                return error = "attribute '" + a.Name + "' has the wrong size", false;
        return true;
    }

    void Mesh::AddFace(std::initializer_list<int32_t> verts)
    {
        auto& corners = CornerVerts.Write();
        auto& offsets = FaceOffsets.Write();
        if (offsets.empty())
            offsets.push_back(0);
        corners.insert(corners.end(), verts.begin(), verts.end());
        offsets.push_back(static_cast<int32_t>(corners.size()));
    }

    Mesh Mesh::FromTriangles(std::vector<Float3>&& positions, std::vector<int32_t>&& indices)
    {
        Mesh m;
        std::vector<int32_t> offsets;
        if (!indices.empty())
        {
            offsets.resize(indices.size() / 3 + 1);
            for (size_t i = 0; i < offsets.size(); ++i)
                offsets[i] = static_cast<int32_t>(i * 3);
        }
        m.Positions.Set(std::move(positions));
        m.CornerVerts.Set(std::move(indices));
        m.FaceOffsets.Set(std::move(offsets));
        return m;
    }

    // ============================================================ Curves / Instances / Volume
    std::vector<Float3> Curves::Tangents() const
    {
        const auto& p = Positions.Get();
        const auto& offsets = SplineOffsets.Get();
        std::vector<Float3> t(p.size(), Float3{0, 1, 0});
        for (size_t s = 0; s + 1 < offsets.size(); ++s)
        {
            const int32_t b = offsets[s], n = offsets[s + 1] - b;
            const bool cyclic = s < Cyclic.Size() && Cyclic[s];
            for (int32_t i = 0; i < n; ++i)
            {
                const int32_t prev = i > 0 ? i - 1 : (cyclic ? n - 1 : 0), next = i + 1 < n ? i + 1 : (cyclic ? 0 : n - 1);
                // 前後の向きを正規化して足す（点の間隔が不揃いでも角の二等分になる）
                const Float3 d0 = Normalize(p[b + i] - p[b + prev], {0, 0, 0}), d1 = Normalize(p[b + next] - p[b + i], {0, 0, 0});
                t[b + i] = Normalize(d0 + d1, Normalize(d1));
            }
        }
        return t;
    }

    int32_t Instances::AddPrototype(const Prototype& p)
    {
        for (size_t i = 0; i < Prototypes.size(); ++i)
            if (Prototypes[i] == p)
                return static_cast<int32_t>(i);
        Prototypes.push_back(p);
        return static_cast<int32_t>(Prototypes.size() - 1);
    }

    float Volume::Sample(const Float3& p) const
    {
        const Float3 g = (p - Origin) / VoxelSize;
        const float fx = std::floor(g.x), fy = std::floor(g.y), fz = std::floor(g.z);
        // 範囲外の判定を整数変換の前に行う（大きな値の変換は未定義）
        if (!(fx >= -1 && fy >= -1 && fz >= -1 && fx <= Nx && fy <= Ny && fz <= Nz))
            return Background;
        const int x = static_cast<int>(fx), y = static_cast<int>(fy), z = static_cast<int>(fz);
        const auto& v = Values.Get();
        const auto at = [&](int i, int j, int k) {
            return i < 0 || j < 0 || k < 0 || i >= Nx || j >= Ny || k >= Nz ? Background : v[Index(i, j, k)];
        };
        const float u = g.x - fx, w = g.y - fy, t = g.z - fz;
        const float a = Lerp(Lerp(at(x, y, z), at(x + 1, y, z), u), Lerp(at(x, y + 1, z), at(x + 1, y + 1, z), u), w);
        const float b = Lerp(Lerp(at(x, y, z + 1), at(x + 1, y, z + 1), u), Lerp(at(x, y + 1, z + 1), at(x + 1, y + 1, z + 1), u), w);
        return Lerp(a, b, t);
    }
    Float3 Volume::Gradient(const Float3& p) const
    {
        const float h = VoxelSize * 0.5f;
        return Float3{Sample(p + Float3{h, 0, 0}) - Sample(p - Float3{h, 0, 0}),
                      Sample(p + Float3{0, h, 0}) - Sample(p - Float3{0, h, 0}),
                      Sample(p + Float3{0, 0, h}) - Sample(p - Float3{0, 0, h})} / (2 * h);
    }

    // ============================================================ GeometrySet
    int32_t GeometrySet::MaterialSlot(const std::string& name)
    {
        for (size_t i = 0; i < Materials.size(); ++i)
            if (Materials[i] == name)
                return static_cast<int32_t>(i);
        // スロット 0 は「割り当てなし」に使う。既存の面が material_index を持たないとき 0 を指すため
        if (Materials.empty())
            Materials.push_back("");
        if (name.empty())
            return 0;
        Materials.push_back(name);
        return static_cast<int32_t>(Materials.size() - 1);
    }

    Bounds GeometrySet::ComputeBounds(bool includeInstances) const
    {
        Bounds b;
        if (MeshData)
            b.Add(MeshData->ComputeBounds());
        if (Points)
            for (const auto& p : Points->Positions.Get())
                b.Add(p);
        if (CurveData)
            for (const auto& p : CurveData->Positions.Get())
                b.Add(p);
        if (SdfData)
            b.Add(SdfData->Box);
        if (VolumeData && VolumeData->Count())
            b.Add(VolumeData->Box());
        if (InstanceData && includeInstances)
        {
            std::vector<Bounds> prototypes;
            for (const auto& p : InstanceData->Prototypes)
            {
                Bounds box;
                if (p.Geometry)
                    box = p.Geometry->ComputeBounds();
                prototypes.push_back(box);
            }
            for (size_t i = 0; i < InstanceData->Count(); ++i)
            {
                const auto& box = prototypes[InstanceData->PrototypeIndex[i]];
                if (box.Valid())
                    b.Add(box.Transformed(InstanceData->Transforms[i]));
                else
                    b.Add(InstanceData->Transforms[i].Translation());
            }
        }
        return b;
    }

    size_t GeometrySet::Bytes() const
    {
        size_t n = sizeof(*this);
        if (MeshData)
            n += MeshData->Bytes();
        if (Points)
            n += Points->Positions.Bytes() + Points->Attributes.Bytes();
        if (CurveData)
            n += CurveData->Positions.Bytes() + CurveData->SplineOffsets.Bytes() + CurveData->Attributes.Bytes();
        if (InstanceData)
        {
            n += InstanceData->Transforms.Bytes() + InstanceData->PrototypeIndex.Bytes() + InstanceData->Attributes.Bytes();
            for (const auto& p : InstanceData->Prototypes)
                n += p.Geometry ? p.Geometry->Bytes() : 0;
        }
        if (VolumeData)
            n += VolumeData->Values.Bytes();
        return n;
    }

    GeometrySet::Stats GeometrySet::ComputeStats() const
    {
        Stats s;
        if (MeshData)
            s.Vertices = MeshData->VertexCount(), s.Faces = MeshData->FaceCount(), s.Triangles = MeshData->TriangleCount();
        s.RealizedTriangles = s.Triangles;
        if (Points)
            s.Points = Points->Positions.Size();
        if (CurveData)
            s.Splines = CurveData->SplineCount(), s.CurvePoints = CurveData->Positions.Size();
        if (VolumeData)
            s.Voxels = VolumeData->Count();
        s.HasSdf = SdfData != nullptr;
        if (InstanceData)
        {
            s.Instances = InstanceData->Count();
            std::vector<size_t> triangles;
            for (const auto& p : InstanceData->Prototypes)
                triangles.push_back(p.Geometry ? p.Geometry->ComputeStats().RealizedTriangles : 0);
            for (int32_t i : InstanceData->PrototypeIndex.Get())
                s.RealizedTriangles += triangles[i];
        }
        return s;
    }

    // ============================================================ まとめて処理
    GArray Gather(const GArray& source, const std::vector<int32_t>& indices)
    {
        return std::visit(
            [&](const auto& v) -> GArray {
                std::decay_t<decltype(v)> out(indices.size());
                for (size_t i = 0; i < indices.size(); ++i)
                    out[i] = v[indices[i]];
                return out;
            },
            source);
    }

    GeometrySet Transformed(const GeometrySet& geometry, const Matrix& matrix)
    {
        GeometrySet out = geometry;
        const auto transformPoints = [&](CowArray<Float3>& array) {
            auto& p = array.Write();
            ParallelFor(p.size(), 16384, [&](size_t b, size_t e) {
                for (size_t i = b; i < e; ++i)
                    p[i] = matrix.Point(p[i]);
            });
        };
        const auto transformNormals = [&](AttributeSet& attributes) {
            if (const Attribute* a = attributes.Find("normal"); a && a->Type() == SocketType::Vector)
            {
                auto n = std::get<std::vector<Float3>>(*a->Data);
                for (auto& v : n)
                    v = matrix.Normal(v);
                attributes.Set("normal", a->On, std::move(n));
            }
        };
        if (out.MeshData)
        {
            Mesh& m = out.WriteMesh();
            transformPoints(m.Positions);
            transformNormals(m.Attributes);
            if (matrix.Determinant() < 0) // 鏡映は面の向きを戻す
            {
                auto& corners = m.CornerVerts.Write();
                const auto& offsets = m.FaceOffsets.Get();
                std::vector<int32_t> order(corners.size());
                std::iota(order.begin(), order.end(), 0);
                for (size_t f = 0; f + 1 < offsets.size(); ++f)
                    std::reverse(order.begin() + offsets[f], order.begin() + offsets[f + 1]);
                const auto old = corners;
                for (size_t c = 0; c < order.size(); ++c)
                    corners[c] = old[order[c]];
                const auto attributes = m.Attributes.All();
                for (const auto& a : attributes)
                    if (a.On == Domain::Corner)
                        m.Attributes.Set(a.Name, a.On, Gather(*a.Data, order));
                const int32_t gx = m.GridX, gz = m.GridZ;
                m.InvalidateTopology();
                m.GridX = gx, m.GridZ = gz;
            }
            m.InvalidateNormals();
        }
        if (out.Points)
        {
            transformPoints(out.WritePoints().Positions);
            transformNormals(out.WritePoints().Attributes);
        }
        if (out.CurveData)
            transformPoints(out.WriteCurves().Positions);
        if (out.InstanceData)
            for (auto& t : out.WriteInstances().Transforms.Write())
                t = t * matrix;
        if (out.SdfData)
        {
            auto sdf = std::make_shared<Sdf>(*out.SdfData);
            sdf->Root = SdfNode::Transform(sdf->Root, matrix);
            sdf->Box = sdf->Box.Transformed(matrix);
            out.SdfData = sdf;
        }
        if (out.VolumeData)
        {
            // 平行移動だけは格子をずらす。それ以外は変換後の範囲へ再サンプリングする
            Volume v = *out.VolumeData;
            const Matrix& m = matrix;
            const bool translateOnly = m.m[0][0] == 1 && m.m[1][1] == 1 && m.m[2][2] == 1 && m.m[0][1] == 0 &&
                                       m.m[0][2] == 0 && m.m[1][0] == 0 && m.m[1][2] == 0 && m.m[2][0] == 0 && m.m[2][1] == 0;
            Matrix inverse;
            if (translateOnly)
                v.Origin = v.Origin + m.Translation();
            else if (m.InverseAffine(inverse))
            {
                const Bounds box = v.Box().Transformed(m);
                const Volume source = v;
                const float scale = std::cbrt(std::fabs(m.Determinant()));
                v.VoxelSize = source.VoxelSize * scale;
                v.Origin = box.Lo;
                const Float3 cells = box.Size() / v.VoxelSize;
                v.Nx = std::clamp(static_cast<int>(std::ceil(cells.x)) + 1, 2, 256);
                v.Ny = std::clamp(static_cast<int>(std::ceil(cells.y)) + 1, 2, 256);
                v.Nz = std::clamp(static_cast<int>(std::ceil(cells.z)) + 1, 2, 256);
                std::vector<float> values(v.Count());
                ParallelFor(values.size(), 8192, [&](size_t b, size_t e) {
                    for (size_t i = b; i < e; ++i)
                        values[i] = source.Sample(inverse.Point(v.Position(i)));
                });
                v.Values.Set(std::move(values));
            }
            out.Set(std::move(v));
        }
        return out;
    }

    namespace
    {
        // 属性を持たない側を埋める値。色と不透明度の「指定なし」は白・不透明、それ以外は 0
        GArray MissingValues(const std::string& name, SocketType type, size_t count)
        {
            GArray out = MakeArray(type, count);
            if (name == "color" || name == "alpha" || name == "radius")
                std::visit([](auto& v) { std::fill(v.begin(), v.end(), Convert<std::decay_t<decltype(v[0])>>(1.0f)); }, out);
            return out;
        }

        // 属性を連結する。型が違えば最初の型に変換する
        struct AttributeAppender
        {
            AttributeSet Out;

            void Append(const AttributeSet& in, const std::function<size_t(Domain)>& before,
                        const std::function<size_t(Domain)>& added)
            {
                for (const auto& a : in.All())
                    if (!Out.Find(a.Name))
                        Out.Set(a.Name, a.On, MissingValues(a.Name, a.Type(), before(a.On)));
                const auto items = Out.All();
                for (const auto& o : items)
                {
                    const Attribute* a = in.Find(o.Name);
                    const size_t n = added(o.On);
                    GArray tail = a && a->On == o.On ? ConvertArray(*a->Data, o.Type()) : MissingValues(o.Name, o.Type(), n);
                    GArray joined = *o.Data;
                    std::visit(
                        [&](auto& dst) {
                            const auto& src = std::get<std::decay_t<decltype(dst)>>(tail);
                            dst.insert(dst.end(), src.begin(), src.end());
                        },
                        joined);
                    Out.Set(o.Name, o.On, std::move(joined));
                }
            }
        };

        void AppendMesh(Mesh& out, const Mesh& in)
        {
            AttributeAppender attributes{out.Attributes};
            const size_t v = out.VertexCount(), f = out.FaceCount(), c = out.CornerCount();
            // 辺の属性は連結後の辺番号に対応づけられないため引き継がない
            AttributeSet kept;
            for (const auto& a : in.Attributes.All())
                if (a.On != Domain::Edge)
                    kept.Set(a.Name, a.On, a.Data);
            AttributeSet own;
            for (const auto& a : attributes.Out.All())
                if (a.On != Domain::Edge)
                    own.Set(a.Name, a.On, a.Data);
            attributes.Out = own;
            attributes.Append(kept, [&](Domain d) { return d == Domain::Point ? v : (d == Domain::Face ? f : c); },
                              [&](Domain d) {
                                  return d == Domain::Point ? in.VertexCount()
                                                            : (d == Domain::Face ? in.FaceCount() : in.CornerCount());
                              });
            auto& p = out.Positions.Write();
            p.insert(p.end(), in.Positions.Get().begin(), in.Positions.Get().end());
            auto& corners = out.CornerVerts.Write();
            corners.reserve(corners.size() + in.CornerCount());
            for (int32_t i : in.CornerVerts.Get())
                corners.push_back(i + static_cast<int32_t>(v));
            auto& offsets = out.FaceOffsets.Write();
            if (offsets.empty())
                offsets.push_back(0);
            for (size_t i = 1; i <= in.FaceCount(); ++i)
                offsets.push_back(in.FaceOffsets[i] + static_cast<int32_t>(c));
            out.Attributes = attributes.Out;
            out.InvalidateTopology();
        }
    }

    GeometrySet Join(const std::vector<GeometrySet>& parts)
    {
        GeometrySet out;
        for (const auto& part : parts)
        {
            std::vector<int32_t> remap;
            for (const auto& m : part.Materials)
                remap.push_back(out.MaterialSlot(m));
            if (part.MeshData)
            {
                const bool needsRemap = !out.Materials.empty();
                if (!out.MeshData)
                {
                    out.MeshData = part.MeshData;
                    bool identity = true;
                    for (size_t i = 0; i < remap.size(); ++i)
                        identity &= remap[i] == static_cast<int32_t>(i);
                    if (needsRemap && !identity)
                        RemapMaterials(out.WriteMesh(), remap);
                }
                else
                {
                    Mesh copy = *part.MeshData;
                    if (needsRemap)
                        RemapMaterials(copy, remap);
                    if (needsRemap && !out.MeshData->Attributes.Find("material_index"))
                        out.WriteMesh().Attributes.Set("material_index", Domain::Face,
                                                       std::vector<int32_t>(out.MeshData->FaceCount(), 0));
                    AppendMesh(out.WriteMesh(), copy);
                }
            }
            if (part.Points)
            {
                if (!out.Points)
                    out.Points = part.Points;
                else
                {
                    PointCloud& o = out.WritePoints();
                    AttributeAppender a{o.Attributes};
                    const size_t n = o.Positions.Size(), m = part.Points->Positions.Size();
                    a.Append(part.Points->Attributes, [&](Domain) { return n; }, [&](Domain) { return m; });
                    auto& p = o.Positions.Write();
                    p.insert(p.end(), part.Points->Positions.Get().begin(), part.Points->Positions.Get().end());
                    o.Attributes = a.Out;
                }
            }
            if (part.CurveData)
            {
                if (!out.CurveData)
                    out.CurveData = part.CurveData;
                else
                {
                    Curves& o = out.WriteCurves();
                    const Curves& in = *part.CurveData;
                    AttributeAppender a{o.Attributes};
                    a.Append(in.Attributes, [&](Domain d) { return o.DomainSize(d); }, [&](Domain d) { return in.DomainSize(d); });
                    const int32_t base = static_cast<int32_t>(o.Positions.Size());
                    auto& p = o.Positions.Write();
                    p.insert(p.end(), in.Positions.Get().begin(), in.Positions.Get().end());
                    auto& offsets = o.SplineOffsets.Write();
                    if (offsets.empty())
                        offsets.push_back(0);
                    for (size_t i = 1; i <= in.SplineCount(); ++i)
                        offsets.push_back(in.SplineOffsets[i] + base);
                    auto& cyclic = o.Cyclic.Write();
                    cyclic.insert(cyclic.end(), in.Cyclic.Get().begin(), in.Cyclic.Get().end());
                    o.Attributes = a.Out;
                }
            }
            if (part.InstanceData)
            {
                if (!out.InstanceData)
                    out.InstanceData = part.InstanceData;
                else
                {
                    GeoNodes::Instances& o = out.WriteInstances();
                    const GeoNodes::Instances& in = *part.InstanceData;
                    AttributeAppender a{o.Attributes};
                    const size_t n = o.Count(), m = in.Count();
                    a.Append(in.Attributes, [&](Domain) { return n; }, [&](Domain) { return m; });
                    std::vector<int32_t> prototypes;
                    for (const auto& p : in.Prototypes)
                        prototypes.push_back(o.AddPrototype(p));
                    auto& index = o.PrototypeIndex.Write();
                    for (int32_t i : in.PrototypeIndex.Get())
                        index.push_back(prototypes[i]);
                    auto& t = o.Transforms.Write();
                    t.insert(t.end(), in.Transforms.Get().begin(), in.Transforms.Get().end());
                    o.Attributes = a.Out;
                }
            }
            if (part.SdfData)
            {
                if (!out.SdfData)
                    out.SdfData = part.SdfData;
                else // SDF どうしの結合は和集合
                {
                    auto s = std::make_shared<Sdf>(*out.SdfData);
                    s->Root = SdfNode::Combine(SdfNode::Op::Union, s->Root, part.SdfData->Root, 0);
                    s->Box.Add(part.SdfData->Box);
                    out.SdfData = s;
                }
            }
            if (part.VolumeData && !out.VolumeData) // 複数ボリュームは Volume Boolean で明示的に合成する
                out.VolumeData = part.VolumeData;
        }
        return out;
    }

    bool RealizeInstances(GeometrySet& geometry, size_t maxTriangles, std::string& error)
    {
        if (!geometry.InstanceData)
            return true;
        const auto stats = geometry.ComputeStats();
        if (stats.RealizedTriangles > maxTriangles)
        {
            error = "展開すると " + std::to_string(stats.RealizedTriangles) + " 三角形になり、上限 " +
                    std::to_string(maxTriangles) + " を超えます";
            return false;
        }
        const auto instances = geometry.InstanceData;
        // 連結を 1 個ずつ行うと O(n²) になるので、プロトタイプごとに位置を直接書き込む
        std::vector<GeometrySet> parts;
        GeometrySet base = geometry;
        base.InstanceData.reset();
        parts.push_back(base);
        bool hasAsset = false;
        for (size_t p = 0; p < instances->Prototypes.size(); ++p)
        {
            const auto& prototype = instances->Prototypes[p];
            if (!prototype.Geometry)
            {
                hasAsset = true;
                continue;
            }
            GeometrySet source = *prototype.Geometry;
            if (!RealizeInstances(source, maxTriangles, error))
                return false;
            std::vector<int32_t> members;
            for (size_t i = 0; i < instances->Count(); ++i)
                if (instances->PrototypeIndex[i] == static_cast<int32_t>(p))
                    members.push_back(static_cast<int32_t>(i));
            if (members.empty())
                continue;
            if (source.MeshData)
            {
                const Mesh& in = *source.MeshData;
                const size_t nv = in.VertexCount(), nc = in.CornerCount(), nf = in.FaceCount(), k = members.size();
                if (nv * k > 0x7fffffffu || nc * k > 0x7fffffffu)
                    return error = "展開後の要素数が 32bit の上限を超えます", false;
                Mesh out;
                std::vector<Float3> positions(nv * k);
                std::vector<int32_t> corners(nc * k), offsets(nf * k + 1);
                std::vector<uint8_t> flipped(k);
                ParallelFor(k, 64, [&](size_t b, size_t e) {
                    for (size_t j = b; j < e; ++j)
                    {
                        const Matrix& m = instances->Transforms[members[j]];
                        for (size_t v = 0; v < nv; ++v)
                            positions[j * nv + v] = m.Point(in.Positions[v]);
                        flipped[j] = m.Determinant() < 0;
                        for (size_t f = 0; f < nf; ++f)
                        {
                            const int32_t fb = in.FaceOffsets[f], fe = in.FaceOffsets[f + 1];
                            offsets[j * nf + f] = static_cast<int32_t>(j * nc) + fb;
                            for (int32_t c = fb; c < fe; ++c)
                                corners[j * nc + c] =
                                    in.CornerVerts[flipped[j] ? fe - 1 - (c - fb) : c] + static_cast<int32_t>(j * nv);
                        }
                    }
                });
                offsets.back() = static_cast<int32_t>(corners.size());
                out.Positions.Set(std::move(positions));
                out.CornerVerts.Set(std::move(corners));
                out.FaceOffsets.Set(std::move(offsets));
                out.SmoothShade = in.SmoothShade;
                const auto repeat = [&](const GArray& data) {
                    return std::visit(
                        [&](const auto& v) -> GArray {
                            std::decay_t<decltype(v)> r;
                            r.reserve(v.size() * k);
                            for (size_t j = 0; j < k; ++j)
                                r.insert(r.end(), v.begin(), v.end());
                            return r;
                        },
                        data);
                };
                for (const auto& a : in.Attributes.All())
                    if (a.On != Domain::Edge && a.Name != "normal")
                        out.Attributes.Set(a.Name, a.On, repeat(*a.Data));
                // インスタンス属性は頂点へ広げる（同名のメッシュ属性があればメッシュ側を優先）
                for (const auto& a : instances->Attributes.All())
                    if (!out.Attributes.Find(a.Name))
                    {
                        std::vector<int32_t> index(nv * k);
                        for (size_t j = 0; j < k; ++j)
                            std::fill_n(index.begin() + j * nv, nv, members[j]);
                        out.Attributes.Set(a.Name, Domain::Point, Gather(*a.Data, index));
                    }
                GeometrySet part;
                part.Materials = source.Materials;
                part.Set(std::move(out));
                parts.push_back(std::move(part));
            }
            GeometrySet rest = source;
            rest.MeshData.reset();
            if (!rest.Empty())
                for (int32_t i : members)
                    parts.push_back(Transformed(rest, instances->Transforms[i]));
        }
        GeometrySet joined = Join(parts);
        if (hasAsset) // アセット参照は展開できないので、インスタンスのまま残す
        {
            std::vector<uint8_t> keep(instances->Count());
            for (size_t i = 0; i < keep.size(); ++i)
                keep[i] = !instances->Prototypes[instances->PrototypeIndex[i]].Geometry;
            joined.Set(FilterInstances(*instances, keep));
        }
        geometry = std::move(joined);
        return true;
    }

    namespace
    {
        std::vector<int32_t> KeptIndices(const std::vector<uint8_t>& keep)
        {
            std::vector<int32_t> out;
            for (size_t i = 0; i < keep.size(); ++i)
                if (keep[i])
                    out.push_back(static_cast<int32_t>(i));
            return out;
        }

        Mesh SubMesh(const Mesh& mesh, const std::vector<int32_t>& verts, const std::vector<int32_t>& faces)
        {
            Mesh out;
            std::vector<int32_t> vertexMap(mesh.VertexCount(), -1), corners, sourceCorners, offsets{0};
            std::vector<Float3> positions(verts.size());
            for (size_t i = 0; i < verts.size(); ++i)
                vertexMap[verts[i]] = static_cast<int32_t>(i), positions[i] = mesh.Positions[verts[i]];
            for (int32_t f : faces)
            {
                for (int32_t c = mesh.FaceOffsets[f]; c < mesh.FaceOffsets[f + 1]; ++c)
                    corners.push_back(vertexMap[mesh.CornerVerts[c]]), sourceCorners.push_back(c);
                offsets.push_back(static_cast<int32_t>(corners.size()));
            }
            out.Positions.Set(std::move(positions));
            out.CornerVerts.Set(std::move(corners));
            out.FaceOffsets.Set(std::move(offsets));
            out.SmoothShade = mesh.SmoothShade;
            for (const auto& a : mesh.Attributes.All())
                if (a.On == Domain::Point)
                    out.Attributes.Set(a.Name, a.On, Gather(*a.Data, verts));
                else if (a.On == Domain::Face)
                    out.Attributes.Set(a.Name, a.On, Gather(*a.Data, faces));
                else if (a.On == Domain::Corner)
                    out.Attributes.Set(a.Name, a.On, Gather(*a.Data, sourceCorners));
            return out;
        }
    }

    Mesh FilterMeshFaces(const Mesh& mesh, const std::vector<uint8_t>& keepFace)
    {
        // 残した面が使う頂点だけを残す
        std::vector<uint8_t> keepVertex(mesh.VertexCount());
        for (size_t f = 0; f < mesh.FaceCount(); ++f)
            if (keepFace[f])
                for (int32_t c = mesh.FaceOffsets[f]; c < mesh.FaceOffsets[f + 1]; ++c)
                    keepVertex[mesh.CornerVerts[c]] = 1;
        return SubMesh(mesh, KeptIndices(keepVertex), KeptIndices(keepFace));
    }
    Mesh FilterMeshVertices(const Mesh& mesh, const std::vector<uint8_t>& keepVertex)
    {
        std::vector<uint8_t> keepFace(mesh.FaceCount(), 1);
        for (size_t f = 0; f < mesh.FaceCount(); ++f)
            for (int32_t c = mesh.FaceOffsets[f]; c < mesh.FaceOffsets[f + 1]; ++c)
                keepFace[f] &= keepVertex[mesh.CornerVerts[c]];
        return SubMesh(mesh, KeptIndices(keepVertex), KeptIndices(keepFace));
    }
    PointCloud FilterPoints(const PointCloud& points, const std::vector<uint8_t>& keep)
    {
        const auto index = KeptIndices(keep);
        PointCloud out;
        std::vector<Float3> p(index.size());
        for (size_t i = 0; i < index.size(); ++i)
            p[i] = points.Positions[index[i]];
        out.Positions.Set(std::move(p));
        for (const auto& a : points.Attributes.All())
            out.Attributes.Set(a.Name, a.On, Gather(*a.Data, index));
        return out;
    }
    Instances FilterInstances(const Instances& instances, const std::vector<uint8_t>& keep)
    {
        const auto index = KeptIndices(keep);
        Instances out;
        out.Prototypes = instances.Prototypes;
        std::vector<int32_t> prototypes(index.size());
        std::vector<Matrix> transforms(index.size());
        for (size_t i = 0; i < index.size(); ++i)
            prototypes[i] = instances.PrototypeIndex[index[i]], transforms[i] = instances.Transforms[index[i]];
        out.PrototypeIndex.Set(std::move(prototypes));
        out.Transforms.Set(std::move(transforms));
        for (const auto& a : instances.Attributes.All())
            out.Attributes.Set(a.Name, a.On, Gather(*a.Data, index));
        return out;
    }

    Mesh Triangulated(const Mesh& mesh)
    {
        if (mesh.CornerCount() == mesh.FaceCount() * 3)
            return mesh;
        Mesh out;
        std::vector<int32_t> corners, sourceCorners, sourceFaces;
        corners.reserve(mesh.TriangleCount() * 3);
        const auto& p = mesh.Positions.Get();
        std::vector<int32_t> ring;
        for (size_t f = 0; f < mesh.FaceCount(); ++f)
        {
            const int32_t b = mesh.FaceOffsets[f], n = mesh.FaceOffsets[f + 1] - b;
            const auto emit = [&](int32_t i, int32_t j, int32_t k) {
                for (int32_t c : {i, j, k})
                    corners.push_back(mesh.CornerVerts[b + c]), sourceCorners.push_back(b + c);
                sourceFaces.push_back(static_cast<int32_t>(f));
            };
            const auto at = [&](int32_t i) { return p[mesh.CornerVerts[b + i]]; };
            if (n == 3)
                emit(0, 1, 2);
            else if (n == 4)
            {
                // 短い対角線で割る（凹四角形では内側の対角線を選ぶ）
                const Float3 normal = Cross(at(2) - at(0), at(3) - at(1));
                const bool convex02 = Dot(Cross(at(1) - at(0), at(2) - at(0)), normal) > 0 && Dot(Cross(at(2) - at(0), at(3) - at(0)), normal) > 0;
                const bool convex13 = Dot(Cross(at(2) - at(1), at(3) - at(1)), normal) > 0 && Dot(Cross(at(3) - at(1), at(0) - at(1)), normal) > 0;
                const bool use02 = convex02 && (!convex13 || Length(at(2) - at(0)) <= Length(at(3) - at(1)));
                if (use02 || !convex13)
                    emit(0, 1, 2), emit(0, 2, 3);
                else
                    emit(1, 2, 3), emit(1, 3, 0);
            }
            else
            {
                // 耳刈り法。凹多角形にも使える。退化して耳が無ければ扇形に割る
                const Float3 normal = mesh.FaceNormals()[f];
                ring.resize(n);
                std::iota(ring.begin(), ring.end(), 0);
                while (ring.size() > 3)
                {
                    bool cut = false;
                    for (size_t i = 0; i < ring.size() && !cut; ++i)
                    {
                        const int32_t ia = ring[(i + ring.size() - 1) % ring.size()], ib = ring[i], ic = ring[(i + 1) % ring.size()];
                        const Float3 a = at(ia), q = at(ib), c = at(ic);
                        if (Dot(Cross(q - a, c - a), normal) <= 0)
                            continue;
                        bool inside = false;
                        for (int32_t other : ring)
                        {
                            if (other == ia || other == ib || other == ic)
                                continue;
                            const Float3 o = at(other);
                            inside |= Dot(Cross(q - a, o - a), normal) >= 0 && Dot(Cross(c - q, o - q), normal) >= 0 &&
                                      Dot(Cross(a - c, o - c), normal) >= 0;
                        }
                        if (inside)
                            continue;
                        emit(ia, ib, ic);
                        ring.erase(ring.begin() + static_cast<std::ptrdiff_t>(i));
                        cut = true;
                    }
                    if (!cut)
                    {
                        for (size_t i = 1; i + 1 < ring.size(); ++i)
                            emit(ring[0], ring[i], ring[i + 1]);
                        ring.clear();
                    }
                }
                if (ring.size() == 3)
                    emit(ring[0], ring[1], ring[2]);
            }
        }
        std::vector<int32_t> offsets(sourceFaces.size() + 1);
        for (size_t i = 0; i < offsets.size(); ++i)
            offsets[i] = static_cast<int32_t>(i * 3);
        out.Positions = mesh.Positions;
        out.CornerVerts.Set(std::move(corners));
        out.FaceOffsets.Set(std::move(offsets));
        out.SmoothShade = mesh.SmoothShade;
        out.GridX = mesh.GridX, out.GridZ = mesh.GridZ;
        for (const auto& a : mesh.Attributes.All())
            if (a.On == Domain::Point)
                out.Attributes.Set(a.Name, a.On, a.Data);
            else if (a.On == Domain::Face)
                out.Attributes.Set(a.Name, a.On, Gather(*a.Data, sourceFaces));
            else if (a.On == Domain::Corner)
                out.Attributes.Set(a.Name, a.On, Gather(*a.Data, sourceCorners));
        return out;
    }

    // ============================================================ ドメイン変換
    namespace
    {
        // dst[to] = 平均(src[from])。Bool は「すべて true のとき true」（面の選択が隣へ広がらない）、Int は四捨五入
        template <typename Visit> GArray Average(const GArray& source, size_t count, const Visit& forEachPair)
        {
            return std::visit(
                [&](const auto& v) -> GArray {
                    using T = std::decay_t<decltype(v[0])>;
                    std::vector<T> out(count);
                    std::vector<int32_t> n(count);
                    if constexpr (std::is_same_v<T, uint8_t>)
                    {
                        std::fill(out.begin(), out.end(), uint8_t{1});
                        forEachPair([&](size_t from, size_t to) { out[to] &= v[from] != 0, ++n[to]; });
                        for (size_t i = 0; i < count; ++i)
                            out[i] = n[i] ? out[i] : uint8_t{0};
                    }
                    else if constexpr (std::is_same_v<T, int32_t>)
                    {
                        std::vector<double> sum(count);
                        forEachPair([&](size_t from, size_t to) { sum[to] += v[from], ++n[to]; });
                        for (size_t i = 0; i < count; ++i)
                            out[i] = n[i] ? static_cast<int32_t>(std::lround(sum[i] / n[i])) : 0;
                    }
                    else
                    {
                        forEachPair([&](size_t from, size_t to) { out[to] = out[to] + v[from], ++n[to]; });
                        for (size_t i = 0; i < count; ++i)
                            if (n[i])
                                out[i] = out[i] * (1.0f / static_cast<float>(n[i]));
                    }
                    return out;
                },
                source);
        }
    }

    GArray AdaptDomain(const Mesh& mesh, const GArray& source, Domain from, Domain to)
    {
        if (from == to)
            return source;
        const auto& corners = mesh.CornerVerts.Get();
        const auto& topo = mesh.Topo();
        // 1 対多（面→角、点→角、辺→角）は複製、それ以外は接続する要素の平均
        if (to == Domain::Corner)
            return Gather(source, from == Domain::Point ? corners : (from == Domain::Face ? topo.CornerFaces : topo.CornerEdges));
        const auto target = [&](Domain d, size_t c, const auto& fn) {
            if (d == Domain::Point)
                fn(corners[c]);
            else if (d == Domain::Face)
                fn(topo.CornerFaces[c]);
            else if (d == Domain::Edge)
                fn(topo.CornerEdges[c]);
            else
                fn(static_cast<int32_t>(c));
        };
        if (from == Domain::Point && to == Domain::Edge)
            return Average(source, topo.Edges.size(), [&](const auto& add) {
                for (size_t e = 0; e < topo.Edges.size(); ++e)
                    add(topo.Edges[e].A, e), add(topo.Edges[e].B, e);
            });
        if (from == Domain::Edge && to == Domain::Point)
            return Average(source, mesh.VertexCount(), [&](const auto& add) {
                for (size_t e = 0; e < topo.Edges.size(); ++e)
                    add(e, topo.Edges[e].A), add(e, topo.Edges[e].B);
            });
        return Average(source, mesh.DomainSize(to), [&](const auto& add) {
            for (size_t c = 0; c < corners.size(); ++c)
                target(from, c, [&](int32_t a) { target(to, c, [&](int32_t b) { add(a, b); }); });
        });
    }

    GArray AdaptDomain(const Curves& curves, const GArray& source, Domain from, Domain to)
    {
        if (from == to)
            return source;
        const auto& offsets = curves.SplineOffsets.Get();
        if (to == Domain::Point)
        {
            std::vector<int32_t> index(curves.Positions.Size());
            for (size_t s = 0; s + 1 < offsets.size(); ++s)
                std::fill(index.begin() + offsets[s], index.begin() + offsets[s + 1], static_cast<int32_t>(s));
            return Gather(source, index);
        }
        return Average(source, curves.SplineCount(), [&](const auto& add) {
            for (size_t s = 0; s + 1 < offsets.size(); ++s)
                for (int32_t i = offsets[s]; i < offsets[s + 1]; ++i)
                    add(i, s);
        });
    }
}
