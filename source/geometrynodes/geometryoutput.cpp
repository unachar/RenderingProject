#include "geometryoutput.h"
#include "geometryfield.h"
#include "geoparallel.h"
#include <map>

namespace GeoNodes
{
    const std::vector<BuiltinMaterial>& BuiltinMaterials()
    {
        static const std::vector<BuiltinMaterial> materials{
            {"Default", {0.62f, 0.62f, 0.62f, 1}, 0.6f, 0, {}, 0},        {"Rock", {0.30f, 0.27f, 0.24f, 1}, 0.9f, 0, {}, 0},
            {"Mossy Rock", {0.22f, 0.25f, 0.14f, 1}, 0.95f, 0, {}, 0},    {"Soil", {0.20f, 0.13f, 0.08f, 1}, 0.95f, 0, {}, 0},
            {"Grass", {0.16f, 0.27f, 0.06f, 1}, 0.9f, 0, {}, 0},          {"Bark", {0.17f, 0.10f, 0.055f, 1}, 0.92f, 0, {}, 0},
            {"Leaves", {0.065f, 0.19f, 0.045f, 1}, 0.75f, 0, {}, 0},      {"Terrain", {1, 1, 1, 1}, 0.92f, 0, {}, 0},
            {"Concrete", {0.52f, 0.50f, 0.47f, 1}, 0.85f, 0, {}, 0},      {"Plaster", {0.74f, 0.68f, 0.58f, 1}, 0.8f, 0, {}, 0},
            {"Brick", {0.42f, 0.17f, 0.11f, 1}, 0.85f, 0, {}, 0},         {"Roof", {0.13f, 0.14f, 0.17f, 1}, 0.7f, 0, {}, 0},
            {"Glass", {0.05f, 0.09f, 0.13f, 1}, 0.06f, 0, {}, 0},         {"Metal", {0.60f, 0.58f, 0.55f, 1}, 0.3f, 1, {}, 0},
            {"Gold", {0.95f, 0.64f, 0.26f, 1}, 0.25f, 1, {}, 0},          {"Glow Blue", {0.05f, 0.1f, 0.2f, 1}, 0.4f, 0, {0.15f, 0.5f, 1}, 6},
            {"Glow Orange", {0.2f, 0.08f, 0.02f, 1}, 0.4f, 0, {1, 0.35f, 0.08f}, 6}, {"Water", {0.01f, 0.05f, 0.09f, 1}, 0.08f, 0, {}, 0},
            {"Snow", {0.88f, 0.90f, 0.94f, 1}, 0.8f, 0, {}, 0},           {"Cloud", {0.95f, 0.95f, 0.97f, 1}, 1, 0, {}, 0}};
        return materials;
    }
    const BuiltinMaterial* FindBuiltinMaterial(const std::string& name)
    {
        if (name.rfind("builtin:", 0) == 0)
            for (const auto& m : BuiltinMaterials())
                if (name.compare(8, std::string::npos, m.Name) == 0)
                    return &m;
        return nullptr;
    }

    namespace
    {
        Float4 HeatColor(float t) // 値の可視化（青 → 緑 → 黄 → 赤）
        {
            t = std::isfinite(t) ? std::clamp(t, 0.0f, 1.0f) : 0;
            const Float3 stops[] = {{0.05f, 0.09f, 0.35f}, {0.04f, 0.38f, 0.42f}, {0.32f, 0.62f, 0.2f}, {0.95f, 0.72f, 0.12f}, {0.75f, 0.08f, 0.04f}};
            const float s = t * 4;
            const int i = (std::min)(static_cast<int>(s), 3);
            const Float3 c = Lerp(stops[i], stops[i + 1], s - float(i));
            return {c.x, c.y, c.z, 1};
        }

        // 属性を色にする。Float は最小〜最大を虹色に、Vector は [-1, 1] を RGB に、Color はそのまま
        std::vector<Float4> Visualize(GArray data)
        {
            if (ArrayType(data) == SocketType::Color)
                return std::get<std::vector<Float4>>(std::move(data));
            std::vector<Float4> out(ArraySize(data));
            if (ArrayType(data) == SocketType::Vector)
            {
                const auto& v = std::get<std::vector<Float3>>(data);
                for (size_t i = 0; i < v.size(); ++i)
                    out[i] = {std::clamp(v[i].x * 0.5f + 0.5f, 0.0f, 1.0f), std::clamp(v[i].y * 0.5f + 0.5f, 0.0f, 1.0f), std::clamp(v[i].z * 0.5f + 0.5f, 0.0f, 1.0f), 1};
                return out;
            }
            const auto v = ConvertTo<float>(std::move(data));
            float lo = (std::numeric_limits<float>::max)(), hi = -lo;
            for (float x : v)
                if (std::isfinite(x))
                    lo = (std::min)(lo, x), hi = (std::max)(hi, x);
            for (size_t i = 0; i < v.size(); ++i)
                out[i] = HeatColor(hi > lo ? (v[i] - lo) / (hi - lo) : 0.5f);
            return out;
        }

        struct Source // 1 つの GeometrySet から作った部品（マテリアルごと）
        {
            std::vector<RenderPart> Parts;
        };

        class OutputBuilder
        {
          public:
            OutputBuilder(const OutputSettings& settings, RenderOutput& out) : m_Settings(settings), m_Out(out) {}

            void Add(const GeometrySet& g, const std::vector<Matrix>& transforms, const std::vector<Float4>& colors, const std::vector<int32_t>& ids, bool instanced, int depth)
            {
                if (depth > 8)
                    return Warn("インスタンスの入れ子が深すぎるため、一部を表示していません");
                if (g.MeshData && g.MeshData->FaceCount())
                    for (auto& part : MeshParts(g))
                    {
                        part.Transforms = transforms, part.Colors = colors, part.Ids = ids, part.Instanced = instanced;
                        m_Out.Parts.push_back(std::move(part));
                    }
                if (m_Settings.ShowPoints)
                    AddMarkers(g, transforms);
                if (depth == 0)
                    m_Out.SdfData = g.SdfData, m_Out.VolumeData = g.VolumeData;
                else if (g.SdfData || g.VolumeData)
                    Warn("SDF とボリュームはインスタンスとして描けません。SDF to Mesh を通してください");
                if (!g.InstanceData)
                    return;
                const Instances& in = *g.InstanceData;
                std::vector<Float4> own;
                if (const Attribute* a = in.Attributes.Find(m_Settings.ColorAttribute.empty() ? "color" : m_Settings.ColorAttribute))
                    own = m_Settings.ColorAttribute.empty() ? ConvertTo<Float4>(GArray(*a->Data)) : Visualize(*a->Data);
                const auto instanceIds = EvaluateAs<int32_t>(FieldContext::On(in), Fields::Id());
                for (size_t p = 0; p < in.Prototypes.size(); ++p)
                {
                    std::vector<Matrix> child;
                    std::vector<Float4> childColors;
                    std::vector<int32_t> childIds;
                    for (size_t outer = 0; outer < transforms.size(); ++outer)
                        for (size_t i = 0; i < in.Count(); ++i)
                            if (in.PrototypeIndex[i] == static_cast<int32_t>(p))
                            {
                                child.push_back(depth == 0 ? in.Transforms[i] : in.Transforms[i] * transforms[outer]);
                                childIds.push_back(instanceIds[i]);
                                if (!own.empty())
                                    childColors.push_back(own[i]);
                                else if (!colors.empty())
                                    childColors.push_back(colors[outer]);
                            }
                    if (child.empty())
                        continue;
                    if (in.Prototypes[p].Geometry)
                        Add(*in.Prototypes[p].Geometry, child, childColors, childIds, true, depth + 1);
                    else
                    {
                        RenderPart part;
                        part.Asset = in.Prototypes[p].Asset, part.Transforms = std::move(child), part.Ids = std::move(childIds), part.Instanced = true;
                        m_Out.Parts.push_back(std::move(part));
                    }
                }
            }

            void Finish()
            {
                for (auto& p : m_Out.Parts)
                {
                    const size_t triangles = p.Vertices.size() / 3;
                    m_Out.Triangles += triangles, m_Out.DrawnTriangles += triangles * p.Transforms.size();
                    if (p.Instanced)
                        m_Out.Instances += p.Transforms.size();
                }
            }

          private:
            void Warn(const char* text)
            {
                if (std::find(m_Out.Warnings.begin(), m_Out.Warnings.end(), text) == m_Out.Warnings.end())
                    m_Out.Warnings.push_back(text);
            }

            std::vector<RenderPart> MeshParts(const GeometrySet& g)
            {
                const Mesh tri = Triangulated(*g.MeshData);
                const size_t faces = tri.FaceCount();
                std::vector<RenderPart> parts;
                if (faces * 3 > m_Settings.MaxVertices)
                {
                    Warn("三角形が多すぎるため表示できません。分割数を下げてください");
                    return parts;
                }
                const FieldContext corner = FieldContext::On(tri, Domain::Corner);
                const auto& normals = corner.Normals();
                GArray data;
                std::vector<Float3> uv;
                std::vector<Float4> color;
                std::vector<float> alpha;
                std::vector<int32_t> material(faces);
                if (corner.Lookup("uv", data))
                    uv = ConvertTo<Float3>(std::move(data));
                if (!m_Settings.ColorAttribute.empty())
                {
                    if (corner.Lookup(m_Settings.ColorAttribute, data))
                        color = Visualize(std::move(data));
                }
                else
                {
                    if (corner.Lookup("color", data))
                        color = ConvertTo<Float4>(std::move(data));
                    if (corner.Lookup("alpha", data))
                        alpha = ConvertTo<float>(std::move(data));
                }
                if (FieldContext::On(tri, Domain::Face).Lookup("material_index", data))
                    material = ConvertTo<int32_t>(std::move(data));
                // 面をマテリアルごとに分ける
                std::map<int32_t, std::vector<int32_t>> groups;
                for (size_t f = 0; f < faces; ++f)
                    groups[material[f] >= 0 && material[f] < static_cast<int32_t>(g.Materials.size()) ? material[f] : 0].push_back(static_cast<int32_t>(f));
                for (const auto& [slot, list] : groups)
                {
                    RenderPart part;
                    if (slot < static_cast<int32_t>(g.Materials.size()))
                        part.Material = g.Materials[slot];
                    part.Vertices.resize(list.size() * 3);
                    ParallelFor(list.size(), 4096, [&, &faceList = list](size_t b, size_t e) {
                        for (size_t i = b; i < e; ++i)
                            for (int k = 0; k < 3; ++k)
                            {
                                const size_t c = static_cast<size_t>(faceList[i]) * 3 + k;
                                RenderVertex& v = part.Vertices[i * 3 + k];
                                v.Position = tri.Positions[tri.CornerVerts[c]], v.Normal = Normalize(normals[c]);
                                if (!uv.empty())
                                    v.Uv = {uv[c].x, uv[c].y};
                                else
                                {
                                    // UV が無ければ、面の向きに近い軸から投影する（1 ローカル単位 = UV 1）
                                    const Float3 n = tri.FaceNormals()[faceList[i]];
                                    const float ax = std::fabs(n.x), ay = std::fabs(n.y), az = std::fabs(n.z);
                                    v.Uv = ax > ay && ax > az ? Float2{v.Position.z, v.Position.y} : (ay > az ? Float2{v.Position.x, v.Position.z} : Float2{v.Position.x, v.Position.y});
                                }
                                if (!color.empty())
                                    v.Color = color[c];
                                if (!alpha.empty())
                                    v.Color.w = alpha[c];
                            }
                    });
                    for (const auto& v : part.Vertices)
                        part.Box.Add(v.Position);
                    Hasher h;
                    h.Bytes(part.Vertices.data(), part.Vertices.size() * sizeof(RenderVertex));
                    part.GeometryHash = h.Value;
                    parts.push_back(std::move(part));
                }
                return parts;
            }

            // 点と線を八面体・細い箱で見せる
            void AddMarkers(const GeometrySet& g, const std::vector<Matrix>& outer)
            {
                const Bounds box = g.ComputeBounds();
                const float size = (std::max)(box.Valid() ? Length(box.Size()) * 0.0035f : 0.01f, 1e-4f);
                const auto octahedron = [] {
                    std::vector<RenderVertex> v;
                    const Float3 p[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
                    const int f[8][3] = {{0, 2, 4}, {4, 2, 1}, {1, 2, 5}, {5, 2, 0}, {4, 3, 0}, {1, 3, 4}, {5, 3, 1}, {0, 3, 5}};
                    for (const auto& t : f)
                        for (int k : {0, 2, 1})
                        {
                            RenderVertex r;
                            r.Position = p[t[k]], r.Normal = Normalize(p[t[0]] + p[t[1]] + p[t[2]]), r.Color = {1, 1, 1, 1};
                            v.push_back(r);
                        }
                    for (size_t i = 0; i < v.size(); i += 3)
                        if (Dot(Cross(v[i + 1].Position - v[i].Position, v[i + 2].Position - v[i].Position), v[i].Normal) < 0)
                            std::swap(v[i + 1], v[i + 2]);
                    return v;
                };
                const auto push = [&](std::vector<Matrix> transforms, std::vector<Float4> colors) {
                    if (transforms.empty())
                        return;
                    RenderPart part;
                    part.Vertices = octahedron(), part.Instanced = true, part.Material = "builtin:Default";
                    part.Box.Add(Float3(1.0f)), part.Box.Add(Float3(-1.0f));
                    for (const auto& t : transforms)
                        for (const auto& o : outer)
                            part.Transforms.push_back(t * o);
                    if (outer.size() == 1)
                        part.Colors = std::move(colors);
                    part.GeometryHash = 0x6f637461;
                    m_Out.Parts.push_back(std::move(part));
                };
                if (g.Points && g.Points->Positions.Size())
                {
                    std::vector<Matrix> t;
                    for (const auto& p : g.Points->Positions.Get())
                        t.push_back(Matrix::Compose(p, {}, Float3(size)));
                    std::vector<Float4> colors(t.size(), Float4{1, 0.55f, 0.1f, 1});
                    if (const Attribute* a = g.Points->Attributes.Find(m_Settings.ColorAttribute.empty() ? "color" : m_Settings.ColorAttribute))
                        colors = Visualize(*a->Data);
                    push(std::move(t), std::move(colors));
                }
                if (g.CurveData)
                {
                    const Curves& c = *g.CurveData;
                    std::vector<Matrix> t;
                    for (size_t s = 0; s < c.SplineCount(); ++s)
                    {
                        const int32_t b = c.SplineOffsets[s], e = c.SplineOffsets[s + 1];
                        for (int32_t i = b; i < e; ++i)
                        {
                            const int32_t n = i + 1 < e ? i + 1 : (c.Cyclic[s] ? b : i);
                            const Float3 d = c.Positions[n] - c.Positions[i];
                            if (Length(d) > 0)
                                t.push_back(Matrix::Compose((c.Positions[n] + c.Positions[i]) * 0.5f, AlignYToVector(d), {size * 0.5f, Length(d) * 0.5f, size * 0.5f}));
                        }
                    }
                    push(t, std::vector<Float4>(t.size(), Float4{0.25f, 0.85f, 0.95f, 1}));
                }
            }

            const OutputSettings& m_Settings;
            RenderOutput& m_Out;
        };
    }

    RenderOutput BuildRenderOutput(const GeometrySet& geometry, const OutputSettings& settings)
    {
        RenderOutput out;
        OutputBuilder builder(settings, out);
        builder.Add(geometry, {Matrix{}}, {}, {0}, false, 0);
        builder.Finish();
        return out;
    }
}
