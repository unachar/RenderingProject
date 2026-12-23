#include "geometryfield.h"
#include "geometrygpu.h"
#include "geoparallel.h"

namespace GeoNodes
{
    namespace
    {
        FieldPtr FinishField(FieldNode&& node)
        {
            Hasher h;
            h.Add(static_cast<uint64_t>(node.What)).Add(static_cast<uint64_t>(node.Type)).Add(uint64_t{node.OpCode});
            h.Bytes(node.P.data(), sizeof(node.P));
            h.Add(node.Name).Add(node.Hash); // Barrier は作成側が内容のハッシュを入れてくる
            h.Add(node.Value.x).Add(node.Value.y).Add(node.Value.z).Add(node.Value.w);
            if (node.Ramp)
                h.Bytes(node.Ramp->data(), sizeof(*node.Ramp));
            for (const auto& i : node.In)
            {
                h.Add(i->Hash);
                node.PositionOnly &= i->PositionOnly;
            }
            node.Hash = h.Value;
            return std::make_shared<const FieldNode>(std::move(node));
        }
    }

    namespace Fields
    {
        FieldPtr Constant(float v) { return Constant(Float4{v, v, v, 1}, SocketType::Float); }
        FieldPtr Constant(const Float3& v) { return Constant(Float4{v.x, v.y, v.z, 1}, SocketType::Vector); }
        FieldPtr Constant(const Float4& v, SocketType type)
        {
            FieldNode n;
            n.Type = type;
            n.Value = v;
            return FinishField(std::move(n));
        }
        FieldPtr Position()
        {
            static const FieldPtr field = Op(GEO_OP_POSITION, SocketType::Vector, {});
            return field;
        }
        FieldPtr Normal()
        {
            static const FieldPtr field = [] {
                FieldNode n;
                n.What = FieldNode::Kind::Op, n.OpCode = GEO_OP_NORMAL, n.Type = SocketType::Vector, n.PositionOnly = false;
                return FinishField(std::move(n));
            }();
            return field;
        }
        FieldPtr Index()
        {
            static const FieldPtr field = [] {
                FieldNode n;
                n.What = FieldNode::Kind::Op, n.OpCode = GEO_OP_INDEX, n.Type = SocketType::Int, n.PositionOnly = false;
                return FinishField(std::move(n));
            }();
            return field;
        }
        FieldPtr Id()
        {
            static const FieldPtr field = [] {
                FieldNode n;
                n.What = FieldNode::Kind::Id, n.Type = SocketType::Int, n.PositionOnly = false;
                return FinishField(std::move(n));
            }();
            return field;
        }
        FieldPtr Attribute(const std::string& name, SocketType type)
        {
            FieldNode n;
            n.What = FieldNode::Kind::Attribute, n.Name = name, n.Type = type, n.PositionOnly = false;
            return FinishField(std::move(n));
        }
        FieldPtr Op(uint32_t op, SocketType type, std::vector<FieldPtr> in, std::initializer_list<float> parameters,
                    RampTable ramp)
        {
            FieldNode n;
            n.What = FieldNode::Kind::Op, n.OpCode = op, n.Type = type, n.In = std::move(in), n.Ramp = std::move(ramp);
            std::copy(parameters.begin(), parameters.end(), n.P.begin());
            bool constant = !n.In.empty();
            for (const auto& i : n.In)
                constant &= i->IsConstant();
            FieldPtr field = FinishField(std::move(n));
            return constant ? Constant(EvaluateConstant(field), type) : field;
        }
        FieldPtr Barrier(SocketType type, std::vector<FieldPtr> in, std::shared_ptr<const FieldBarrier> barrier,
                         uint64_t contentHash)
        {
            FieldNode n;
            n.What = FieldNode::Kind::Barrier, n.Type = type, n.In = std::move(in), n.Barrier = std::move(barrier);
            n.Hash = contentHash, n.PositionOnly = false;
            return FinishField(std::move(n));
        }
        FieldPtr Convert(const FieldPtr& f, SocketType to)
        {
            const SocketType from = f->Type;
            if (from == to || !IsNumeric(from) || !IsNumeric(to))
                return f;
            switch (to)
            {
                case SocketType::Float:
                    if (from == SocketType::Vector)
                        return Op(GEO_OP_AVERAGE, to, {f});
                    if (from == SocketType::Color)
                        return Op(GEO_OP_LUMINANCE, to, {f});
                    return Op(GEO_OP_COMPONENT, to, {f}, {0});
                case SocketType::Int:
                    return Op(GEO_OP_ROUND, to, {Convert(f, SocketType::Float)});
                case SocketType::Bool:
                    if (from == SocketType::Vector)
                        return Op(GEO_OP_ANY, to, {f});
                    return Op(GEO_OP_TO_BOOL, to, {Convert(f, SocketType::Float)});
                case SocketType::Vector:
                    if (from == SocketType::Color)
                        return Op(GEO_OP_ADD, to, {f, Constant(Float3{})});
                    return Op(GEO_OP_SPLAT, to, {f});
                default:
                    if (from == SocketType::Vector)
                        return Op(GEO_OP_OPAQUE, to, {f});
                    return Op(GEO_OP_SPLAT, to, {f});
            }
        }
    }

    // ============================================================ FieldContext
    FieldContext FieldContext::On(const Mesh& mesh, Domain domain)
    {
        FieldContext c;
        c.m_Mesh = &mesh, c.m_Domain = domain, c.m_Size = mesh.DomainSize(domain);
        return c;
    }
    FieldContext FieldContext::On(const PointCloud& points)
    {
        FieldContext c;
        c.m_Points = &points, c.m_Size = points.Positions.Size();
        return c;
    }
    FieldContext FieldContext::On(const Curves& curves, Domain domain)
    {
        FieldContext c;
        c.m_Curves = &curves, c.m_Domain = domain, c.m_Size = curves.DomainSize(domain);
        return c;
    }
    FieldContext FieldContext::On(const Instances& instances)
    {
        FieldContext c;
        c.m_Instances = &instances, c.m_Domain = Domain::Instance, c.m_Size = instances.Count();
        return c;
    }
    FieldContext FieldContext::On(const std::vector<Float3>& positions)
    {
        FieldContext c;
        c.m_Raw = &positions, c.m_Domain = Domain::Voxel, c.m_Size = positions.size();
        return c;
    }

    const std::vector<Float3>& FieldContext::Positions() const
    {
        if (m_Raw)
            return *m_Raw;
        if (m_Mesh && m_Domain == Domain::Point)
            return m_Mesh->Positions.Get();
        if (m_Points)
            return m_Points->Positions.Get();
        if (m_Curves && m_Domain == Domain::Point)
            return m_Curves->Positions.Get();
        if (!m_HasPositions)
        {
            if (m_Mesh)
                m_Positions = std::get<std::vector<Float3>>(AdaptDomain(*m_Mesh, GArray(m_Mesh->Positions.Get()), Domain::Point, m_Domain));
            else if (m_Curves)
                m_Positions = std::get<std::vector<Float3>>(AdaptDomain(*m_Curves, GArray(m_Curves->Positions.Get()), Domain::Point, m_Domain));
            else if (m_Instances)
                for (const auto& t : m_Instances->Transforms.Get())
                    m_Positions.push_back(t.Translation());
            m_HasPositions = true;
        }
        return m_Positions;
    }

    const std::vector<Float3>& FieldContext::Normals() const
    {
        if (!m_HasNormals)
        {
            GArray custom;
            if (Lookup("normal", custom) && ArrayType(custom) == SocketType::Vector)
                m_Normals = std::get<std::vector<Float3>>(std::move(custom));
            else if (m_Mesh)
            {
                if (m_Domain == Domain::Face)
                    m_Normals = m_Mesh->FaceNormals();
                else if (m_Domain == Domain::Corner && !m_Mesh->SmoothShade)
                    m_Normals = std::get<std::vector<Float3>>(AdaptDomain(*m_Mesh, GArray(m_Mesh->FaceNormals()), Domain::Face, m_Domain));
                else
                    m_Normals = std::get<std::vector<Float3>>(AdaptDomain(*m_Mesh, GArray(m_Mesh->VertexNormals()), Domain::Point, m_Domain));
            }
            else if (m_Instances)
                for (const auto& t : m_Instances->Transforms.Get())
                    m_Normals.push_back(Normalize(t.Vector({0, 1, 0})));
            else
                m_Normals.assign(m_Size, Float3{0, 1, 0});
            m_HasNormals = true;
        }
        return m_Normals;
    }

    bool FieldContext::Lookup(const std::string& name, GArray& out) const
    {
        if (name == "position")
            return out = Positions(), true;
        if (m_Instances && name == ".prototype")
            return out = m_Instances->PrototypeIndex.Get(), true;
        const AttributeSet* set = m_Mesh        ? &m_Mesh->Attributes
                                  : m_Points    ? &m_Points->Attributes
                                  : m_Curves    ? &m_Curves->Attributes
                                  : m_Instances ? &m_Instances->Attributes
                                                : nullptr;
        const Attribute* a = set ? set->Find(name) : nullptr;
        if (!a)
            return false;
        if (a->On == m_Domain)
            out = *a->Data;
        else if (m_Mesh)
            out = AdaptDomain(*m_Mesh, *a->Data, a->On, m_Domain);
        else if (m_Curves)
            out = AdaptDomain(*m_Curves, *a->Data, a->On, m_Domain);
        else
            return false;
        return true;
    }

    // ============================================================ 評価
    ProgramBuilder::Value FieldCompiler::Compile(const FieldPtr& root)
    {
        // 深いグラフでもスタックを使い切らないよう、明示的なスタックで後順に処理する
        std::vector<const FieldNode*> stack{root.get()};
        const auto find = [&](const FieldNode* n) {
            for (const auto& [node, value] : m_Done)
                if (node == n || node->Hash == n->Hash)
                    return value;
            return ProgramBuilder::kNone;
        };
        while (!stack.empty())
        {
            const FieldNode* n = stack.back();
            if (find(n) != ProgramBuilder::kNone)
            {
                stack.pop_back();
                continue;
            }
            const uint32_t lanes = LaneCount(n->Type);
            ProgramBuilder::Value value = ProgramBuilder::kNone;
            if (n->What == FieldNode::Kind::Constant)
                value = m_Builder.Constant(n->Value, lanes);
            else if (n->What == FieldNode::Kind::Op)
            {
                bool ready = true;
                ProgramBuilder::Value in[3] = {ProgramBuilder::kNone, ProgramBuilder::kNone, ProgramBuilder::kNone};
                for (size_t i = 0; i < n->In.size() && i < 3; ++i)
                    if ((in[i] = find(n->In[i].get())) == ProgramBuilder::kNone)
                        stack.push_back(n->In[i].get()), ready = false;
                if (!ready)
                    continue;
                if (n->OpCode == GEO_OP_POSITION)
                    value = m_Position != ProgramBuilder::kNone ? m_Position : (m_Position = m_Builder.Position());
                else
                {
                    const auto& p = n->P;
                    value = m_Builder.Emit(n->OpCode, lanes, in[0], in[1], in[2],
                                           {p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11]},
                                           n->Ramp ? m_Builder.AddRamp(n->Ramp) : 0);
                }
            }
            else
            {
                External.push_back(n);
                value = m_Builder.Emit(GEO_OP_INPUT, lanes, ProgramBuilder::kNone, ProgramBuilder::kNone,
                                       ProgramBuilder::kNone, {}, m_Builder.AddInput());
            }
            m_Done.emplace_back(n, value);
            stack.pop_back();
        }
        return find(root.get());
    }

    Float4 EvaluateConstant(const FieldPtr& field)
    {
        if (field->IsConstant())
            return field->Value;
        ProgramBuilder builder;
        FieldCompiler compiler(builder, ProgramBuilder::kNone);
        const Program program = builder.Finish({compiler.Compile(field)});
        Float4 out;
        const uint32_t lanes = LaneCount(field->Type);
        if (!compiler.External.empty())
            return out;
        program.Run(1, {}, [&](size_t, size_t, size_t, const float* const l[4]) {
            out = lanes == 1 ? Float4{l[0][0], l[0][0], l[0][0], 1} : Float4{l[0][0], l[1][0], l[2][0], lanes > 3 ? l[3][0] : 1};
        }, false);
        return out;
    }

    std::vector<GArray> Evaluate(const FieldContext& context, const std::vector<FieldPtr>& fields)
    {
        std::vector<GArray> results;
        for (const auto& f : fields)
            results.push_back(MakeArray(f->Type, context.Size()));
        if (context.Size() == 0)
            return results;
        // GPU の出力は 2 本まで。軽い式まで巻き込まないよう、1 本ずつ行き先を決める
        constexpr size_t kGpuThreshold = 131072;
        const auto accelerator = context.Size() >= kGpuThreshold ? FieldAccelerator() : nullptr;
        if (accelerator && fields.size() > 1)
        {
            for (size_t i = 0; i < fields.size(); ++i)
                results[i] = std::move(Evaluate(context, {fields[i]})[0]);
            return results;
        }

        ProgramBuilder builder;
        FieldCompiler compiler(builder, ProgramBuilder::kNone);
        std::vector<ProgramBuilder::Value> outputs;
        for (const auto& f : fields)
            outputs.push_back(compiler.Compile(f));
        const Program program = builder.Finish(outputs);

        std::vector<GArray> arrays;
        for (const FieldNode* n : compiler.External)
        {
            if (n->What == FieldNode::Kind::Barrier)
            {
                arrays.push_back(ConvertArray(n->Barrier->Evaluate(context, Evaluate(context, n->In)), n->Type));
                if (ArraySize(arrays.back()) != context.Size())
                    arrays.back() = MakeArray(n->Type, context.Size());
                continue;
            }
            GArray data;
            const std::string& name = n->What == FieldNode::Kind::Id ? "id" : n->Name;
            if (context.Lookup(name, data))
                arrays.push_back(ConvertArray(data, n->Type));
            else if (n->What == FieldNode::Kind::Id)
            {
                std::vector<int32_t> index(context.Size());
                for (size_t i = 0; i < index.size(); ++i)
                    index[i] = static_cast<int32_t>(i);
                arrays.push_back(std::move(index));
            }
            else
                arrays.push_back(MakeArray(n->Type, context.Size())); // 無い属性は 0（ノード側で警告を出す）
        }

        Program::Inputs inputs;
        bool needsNormal = false, needsPosition = false;
        for (const auto& in : program.Code)
            needsNormal |= in.Op == GEO_OP_NORMAL, needsPosition |= in.Op == GEO_OP_POSITION;
        if (needsPosition)
            inputs.Positions = context.Positions().data();
        if (needsNormal)
            inputs.Normals = context.Normals().data();
        inputs.Arrays = &arrays;

        // 重いノイズを大量の要素で評価するときだけ GPU へ回す。転送の往復に見合わない軽い式は CPU の方が速い
        if (accelerator && program.FitsGpu())
        {
            int noise = 0;
            for (const auto& in : program.Code)
                noise += in.Op == GEO_OP_NOISE ? static_cast<int>(in.P[2]) : (in.Op == GEO_OP_CURL ? 12 : 0);
            std::vector<std::vector<Float4>> out;
            if (noise >= 4 && GpuEvaluateField(*accelerator, program, context.Positions(), needsNormal ? &context.Normals() : nullptr, arrays, out))
            {
                for (size_t o = 0; o < results.size(); ++o)
                    std::visit(
                        [&](auto& v) {
                            using T = std::decay_t<decltype(v[0])>;
                            for (size_t i = 0; i < v.size(); ++i)
                                if constexpr (std::is_same_v<T, Float4>)
                                    v[i] = out[o][i];
                                else if constexpr (std::is_same_v<T, Float3>)
                                    v[i] = {out[o][i].x, out[o][i].y, out[o][i].z};
                                else if constexpr (std::is_same_v<T, uint8_t>)
                                    v[i] = out[o][i].x > 0;
                                else if constexpr (std::is_same_v<T, int32_t>)
                                    v[i] = ToInt(out[o][i].x);
                                else
                                    v[i] = out[o][i].x;
                        },
                        results[o]);
                return results;
            }
        }
        program.Run(context.Size(), inputs, [&](size_t o, size_t begin, size_t n, const float* const l[4]) {
            std::visit(
                [&](auto& v) {
                    using T = std::decay_t<decltype(v[0])>;
                    for (size_t i = 0; i < n; ++i)
                        if constexpr (std::is_same_v<T, Float3>)
                            v[begin + i] = {l[0][i], l[1][i], l[2][i]};
                        else if constexpr (std::is_same_v<T, Float4>)
                            v[begin + i] = {l[0][i], l[1][i], l[2][i], l[3][i]};
                        else if constexpr (std::is_same_v<T, uint8_t>)
                            v[begin + i] = l[0][i] > 0;
                        else if constexpr (std::is_same_v<T, int32_t>)
                            v[begin + i] = ToInt(l[0][i]);
                        else
                            v[begin + i] = l[0][i];
                },
                results[o]);
        });
        return results;
    }
}
