#include "geometryio.h"
#include <filesystem>
#include <fstream>

namespace GeoNodes
{
    namespace
    {
        constexpr char kMagic[8] = {'R', 'P', 'G', 'E', 'O', 'S', '0', '1'};

        std::filesystem::path Utf8Path(const std::string& path)
        {
            return std::filesystem::path(std::u8string(path.begin(), path.end()));
        }

        struct Writer
        {
            std::ofstream Out;
            template <typename T> void Pod(const T& v) { Out.write(reinterpret_cast<const char*>(&v), sizeof(T)); }
            void Text(const std::string& s)
            {
                Pod(static_cast<uint32_t>(s.size()));
                Out.write(s.data(), static_cast<std::streamsize>(s.size()));
            }
            template <typename T> void Array(const std::vector<T>& v)
            {
                Pod(static_cast<uint64_t>(v.size()));
                Out.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * sizeof(T)));
            }
            void Attributes(const AttributeSet& set)
            {
                Pod(static_cast<uint32_t>(set.All().size()));
                for (const auto& a : set.All())
                {
                    Text(a.Name), Pod(static_cast<uint8_t>(a.On)), Pod(static_cast<uint8_t>(a.Data->index()));
                    std::visit([&](const auto& v) { Array(v); }, *a.Data);
                }
            }
        };

        struct Reader
        {
            std::ifstream In;
            uint64_t Remaining = 0;
            bool Ok = true;

            void Raw(void* data, uint64_t size)
            {
                // 残りより大きい長さは壊れたファイル。確保する前に弾く
                if (!Ok || size > Remaining)
                {
                    Ok = false;
                    return;
                }
                In.read(static_cast<char*>(data), static_cast<std::streamsize>(size));
                Remaining -= size, Ok = static_cast<bool>(In);
            }
            template <typename T> T Pod()
            {
                T v{};
                Raw(&v, sizeof(T));
                return v;
            }
            std::string Text()
            {
                const auto n = Pod<uint32_t>();
                if (!Ok || n > Remaining)
                    return Ok = false, std::string();
                std::string s(n, '\0');
                Raw(s.data(), n);
                return s;
            }
            template <typename T> std::vector<T> Array()
            {
                const auto n = Pod<uint64_t>();
                if (!Ok || n > Remaining / sizeof(T))
                    return Ok = false, std::vector<T>();
                std::vector<T> v(static_cast<size_t>(n));
                Raw(v.data(), n * sizeof(T));
                return v;
            }
            AttributeSet Attributes()
            {
                AttributeSet set;
                const auto n = Pod<uint32_t>();
                for (uint32_t i = 0; i < n && Ok; ++i)
                {
                    const std::string name = Text();
                    const auto domain = static_cast<Domain>(Pod<uint8_t>());
                    GArray data;
                    switch (Pod<uint8_t>())
                    {
                        case 0: data = Array<float>(); break;
                        case 1: data = Array<int32_t>(); break;
                        case 2: data = Array<uint8_t>(); break;
                        case 3: data = Array<Float3>(); break;
                        case 4: data = Array<Float4>(); break;
                        default: Ok = false;
                    }
                    set.Set(name, domain, std::move(data));
                }
                return set;
            }
        };

        void WriteSet(Writer& w, const GeometrySet& g)
        {
            w.Pod(static_cast<uint32_t>(g.Materials.size()));
            for (const auto& m : g.Materials)
                w.Text(m);
            const uint8_t flags = (g.MeshData ? 1 : 0) | (g.Points ? 2 : 0) | (g.CurveData ? 4 : 0) | (g.InstanceData ? 8 : 0) | (g.VolumeData ? 16 : 0);
            w.Pod(flags);
            if (g.MeshData)
            {
                const Mesh& m = *g.MeshData;
                w.Array(m.Positions.Get()), w.Array(m.CornerVerts.Get()), w.Array(m.FaceOffsets.Get());
                w.Pod(m.GridX), w.Pod(m.GridZ), w.Pod(static_cast<uint8_t>(m.SmoothShade));
                w.Attributes(m.Attributes);
            }
            if (g.Points)
                w.Array(g.Points->Positions.Get()), w.Attributes(g.Points->Attributes);
            if (g.CurveData)
                w.Array(g.CurveData->Positions.Get()), w.Array(g.CurveData->SplineOffsets.Get()), w.Array(g.CurveData->Cyclic.Get()),
                    w.Attributes(g.CurveData->Attributes);
            if (g.InstanceData)
            {
                w.Pod(static_cast<uint32_t>(g.InstanceData->Prototypes.size()));
                for (const auto& p : g.InstanceData->Prototypes)
                {
                    w.Text(p.Asset), w.Pod(static_cast<uint8_t>(p.Geometry != nullptr));
                    if (p.Geometry)
                        WriteSet(w, *p.Geometry);
                }
                w.Array(g.InstanceData->PrototypeIndex.Get()), w.Array(g.InstanceData->Transforms.Get()), w.Attributes(g.InstanceData->Attributes);
            }
            if (g.VolumeData)
            {
                const Volume& v = *g.VolumeData;
                w.Pod(v.Nx), w.Pod(v.Ny), w.Pod(v.Nz), w.Pod(v.Origin), w.Pod(v.VoxelSize), w.Pod(v.Background), w.Text(v.Material), w.Array(v.Values.Get());
            }
        }

        bool ReadSet(Reader& r, GeometrySet& g, std::string& error, int depth)
        {
            if (depth > 16)
                return error = "入れ子が深すぎます", false;
            const auto materials = r.Pod<uint32_t>();
            for (uint32_t i = 0; i < materials && r.Ok; ++i)
                g.Materials.push_back(r.Text());
            const auto flags = r.Pod<uint8_t>();
            if (r.Ok && flags & 1)
            {
                Mesh m;
                m.Positions.Set(r.Array<Float3>()), m.CornerVerts.Set(r.Array<int32_t>()), m.FaceOffsets.Set(r.Array<int32_t>());
                m.GridX = r.Pod<int32_t>(), m.GridZ = r.Pod<int32_t>(), m.SmoothShade = r.Pod<uint8_t>() != 0;
                m.Attributes = r.Attributes();
                if (!r.Ok || !m.Validate(error))
                    return false;
                if (m.GridX > 0 && static_cast<int64_t>(m.GridX) * m.GridZ != static_cast<int64_t>(m.VertexCount()))
                    m.GridX = m.GridZ = 0;
                g.Set(std::move(m));
            }
            const auto sized = [&](const AttributeSet& set, const auto& owner) {
                for (const auto& a : set.All())
                    if (ArraySize(*a.Data) != owner.DomainSize(a.On))
                        return error = "属性の要素数が合いません", false;
                return true;
            };
            if (r.Ok && flags & 2)
            {
                PointCloud p;
                p.Positions.Set(r.Array<Float3>()), p.Attributes = r.Attributes();
                if (!sized(p.Attributes, p))
                    return false;
                g.Set(std::move(p));
            }
            if (r.Ok && flags & 4)
            {
                Curves c;
                c.Positions.Set(r.Array<Float3>()), c.SplineOffsets.Set(r.Array<int32_t>()), c.Cyclic.Set(r.Array<uint8_t>());
                c.Attributes = r.Attributes();
                const auto& o = c.SplineOffsets.Get();
                for (size_t i = 0; i < o.size(); ++i)
                    if (o[i] < (i ? o[i - 1] : 0) || o[i] > static_cast<int32_t>(c.Positions.Size()))
                        return error = "カーブの範囲が正しくありません", false;
                if (c.Cyclic.Size() != c.SplineCount() || (!o.empty() && (o.front() != 0 || o.back() != static_cast<int32_t>(c.Positions.Size()))) || !sized(c.Attributes, c))
                    return error = "カーブの要素数が合いません", false;
                g.Set(std::move(c));
            }
            if (r.Ok && flags & 8)
            {
                Instances i;
                const auto n = r.Pod<uint32_t>();
                for (uint32_t k = 0; k < n && r.Ok; ++k)
                {
                    Prototype p;
                    p.Asset = r.Text();
                    if (r.Pod<uint8_t>())
                    {
                        auto child = std::make_shared<GeometrySet>();
                        if (!ReadSet(r, *child, error, depth + 1))
                            return false;
                        p.Geometry = child;
                    }
                    i.Prototypes.push_back(p);
                }
                i.PrototypeIndex.Set(r.Array<int32_t>()), i.Transforms.Set(r.Array<Matrix>()), i.Attributes = r.Attributes();
                if (i.PrototypeIndex.Size() != i.Transforms.Size() || !sized(i.Attributes, i))
                    return error = "インスタンスの要素数が合いません", false;
                for (int32_t k : i.PrototypeIndex.Get())
                    if (k < 0 || k >= static_cast<int32_t>(i.Prototypes.size()))
                        return error = "インスタンスの参照先がありません", false;
                g.Set(std::move(i));
            }
            if (r.Ok && flags & 16)
            {
                Volume v;
                v.Nx = r.Pod<int32_t>(), v.Ny = r.Pod<int32_t>(), v.Nz = r.Pod<int32_t>(), v.Origin = r.Pod<Float3>();
                v.VoxelSize = r.Pod<float>(), v.Background = r.Pod<float>(), v.Material = r.Text(), v.Values.Set(r.Array<float>());
                if (v.Nx < 1 || v.Ny < 1 || v.Nz < 1 || v.Nx > 4096 || v.Ny > 4096 || v.Nz > 4096 || !(v.VoxelSize > 0) || v.Count() != v.Values.Size())
                    return error = "ボリュームの寸法が正しくありません", false;
                g.Set(std::move(v));
            }
            if (!r.Ok && error.empty())
                error = "ファイルが途中で切れています";
            return r.Ok;
        }

        bool Replace(const std::filesystem::path& temporary, const std::filesystem::path& target, std::string& error)
        {
            std::error_code code;
            std::filesystem::rename(temporary, target, code);
            if (code)
            {
                std::filesystem::remove(target, code);
                std::filesystem::rename(temporary, target, code);
            }
            return code ? (error = code.message(), false) : true;
        }
    }

    bool SaveGeometry(const std::string& path, const GeometrySet& geometry, std::string& error)
    {
        if (path.empty())
            return error = "保存先が指定されていません", false;
        const auto target = Utf8Path(path);
        std::error_code code;
        if (target.has_parent_path())
            std::filesystem::create_directories(target.parent_path(), code);
        auto temporary = target;
        temporary += ".tmp";
        {
            Writer w;
            w.Out.open(temporary, std::ios::binary);
            w.Out.write(kMagic, sizeof(kMagic));
            WriteSet(w, geometry);
            w.Out.flush();
            if (!w.Out)
                return error = "書き込めません", false;
        }
        return Replace(temporary, target, error);
    }

    bool LoadGeometry(const std::string& path, GeometrySet& geometry, std::string& error)
    {
        Reader r;
        const auto file = Utf8Path(path);
        r.In.open(file, std::ios::binary);
        if (path.empty() || !r.In)
            return error = "ファイルを開けません", false;
        std::error_code code;
        r.Remaining = std::filesystem::file_size(file, code);
        char magic[8]{};
        r.Raw(magic, sizeof(magic));
        if (!r.Ok || std::memcmp(magic, kMagic, sizeof(magic)) != 0)
            return error = "Geometry のベイクファイルではありません", false;
        GeometrySet loaded;
        if (!ReadSet(r, loaded, error, 0))
            return false;
        geometry = std::move(loaded);
        return true;
    }

    bool ExportObj(const std::string& path, const GeometrySet& source, std::string& error)
    {
        GeometrySet geometry = source;
        if (!RealizeInstances(geometry, 20'000'000, error))
            return false;
        if (!geometry.MeshData)
            return error = "書き出せるメッシュがありません", false;
        const Mesh& m = *geometry.MeshData;
        std::ofstream out(Utf8Path(path), std::ios::binary);
        const auto& normals = m.VertexNormals();
        for (const auto& p : m.Positions.Get())
            out << "v " << p.x << ' ' << p.y << ' ' << p.z << '\n';
        for (const auto& n : normals)
            out << "vn " << n.x << ' ' << n.y << ' ' << n.z << '\n';
        for (size_t f = 0; f < m.FaceCount(); ++f)
        {
            out << 'f';
            for (int32_t c = m.FaceOffsets[f]; c < m.FaceOffsets[f + 1]; ++c)
                out << ' ' << m.CornerVerts[c] + 1 << "//" << m.CornerVerts[c] + 1;
            out << '\n';
        }
        out.flush();
        return out ? true : (error = "書き込めません", false);
    }
}
