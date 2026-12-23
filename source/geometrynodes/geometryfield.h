#pragma once
// Field：要素ごとに評価される式。ノードは値ではなく式を受け渡し、ジオメトリを処理するノードが
// 自分のコンポーネントとドメインの上で評価する（Blender の Fields と同じ考え方）。
// 数値ソケットの値はすべて FieldPtr で、文脈に依存しないものは定数に畳まれている。
#include "geoprogram.h"

namespace GeoNodes
{
    class FieldNode;
    using FieldPtr = std::shared_ptr<const FieldNode>;
    class FieldContext;

    // 要素ごとの命令で表せない計算（近傍探索、別ジオメトリの標本化など）。入力は同じ文脈で評価済みの配列
    class FieldBarrier
    {
      public:
        virtual ~FieldBarrier() = default;
        virtual GArray Evaluate(const FieldContext& context, const std::vector<GArray>& inputs) const = 0;
    };

    class FieldNode
    {
      public:
        enum class Kind : uint8_t
        {
            Constant, Op, Attribute, Id, Barrier
        };
        Kind What = Kind::Constant;
        SocketType Type = SocketType::Float;
        uint32_t OpCode = GEO_OP_CONST;
        std::array<float, 12> P{};
        std::vector<FieldPtr> In;
        std::string Name; // Attribute
        RampTable Ramp;
        std::shared_ptr<const FieldBarrier> Barrier;
        uint64_t Hash = 0;
        bool PositionOnly = true; // 位置だけで決まる（SDF やボリュームの中で評価できる）
        Float4 Value;             // Constant

        bool IsConstant() const { return What == Kind::Constant; }
    };

    inline uint32_t LaneCount(SocketType t)
    {
        return t == SocketType::Color ? 4u : (t == SocketType::Vector ? 3u : 1u);
    }

    namespace Fields
    {
        FieldPtr Constant(float v);
        FieldPtr Constant(const Float3& v);
        FieldPtr Constant(const Float4& v, SocketType type);
        FieldPtr Position();
        FieldPtr Normal();
        FieldPtr Index();
        FieldPtr Id();
        FieldPtr Attribute(const std::string& name, SocketType type);
        // 入力がすべて定数なら、その場で評価して定数を返す
        FieldPtr Op(uint32_t op, SocketType type, std::vector<FieldPtr> in, std::initializer_list<float> parameters = {},
                    RampTable ramp = nullptr);
        FieldPtr Barrier(SocketType type, std::vector<FieldPtr> in, std::shared_ptr<const FieldBarrier> barrier,
                         uint64_t contentHash);
        FieldPtr Convert(const FieldPtr& field, SocketType type);

        inline FieldPtr Add(const FieldPtr& a, const FieldPtr& b) { return Op(GEO_OP_ADD, a->Type, {a, b}); }
        inline FieldPtr Mul(const FieldPtr& a, const FieldPtr& b) { return Op(GEO_OP_MUL, a->Type, {a, b}); }
    }

    class FieldContext
    {
      public:
        static FieldContext On(const Mesh& mesh, Domain domain);
        static FieldContext On(const PointCloud& points);
        static FieldContext On(const Curves& curves, Domain domain);
        static FieldContext On(const Instances& instances);
        static FieldContext On(const std::vector<Float3>& positions); // 位置だけ（ボクセルなど）

        size_t Size() const { return m_Size; }
        Domain On() const { return m_Domain; }
        const std::vector<Float3>& Positions() const;
        const std::vector<Float3>& Normals() const;
        // 属性をこのドメインへ変換して返す。無ければ false
        bool Lookup(const std::string& name, GArray& out) const;
        const Mesh* SourceMesh() const { return m_Mesh; }
        const Curves* SourceCurves() const { return m_Curves; }

      private:
        const Mesh* m_Mesh = nullptr;
        const PointCloud* m_Points = nullptr;
        const Curves* m_Curves = nullptr;
        const Instances* m_Instances = nullptr;
        const std::vector<Float3>* m_Raw = nullptr;
        Domain m_Domain = Domain::Point;
        size_t m_Size = 0;
        mutable std::vector<Float3> m_Positions, m_Normals;
        mutable bool m_HasPositions = false, m_HasNormals = false;
    };

    // Field を builder へ展開する。position を差し替えられる（SDF の変形後の座標で評価するため）
    class FieldCompiler
    {
      public:
        FieldCompiler(ProgramBuilder& builder, ProgramBuilder::Value position) : m_Builder(builder), m_Position(position) {}
        ProgramBuilder::Value Compile(const FieldPtr& field);
        // 命令にできない葉（属性・バリア）。入力配列の番号順に並ぶ
        std::vector<const FieldNode*> External;

      private:
        ProgramBuilder& m_Builder;
        ProgramBuilder::Value m_Position;
        std::vector<std::pair<const FieldNode*, ProgramBuilder::Value>> m_Done;
    };

    // 複数の Field を 1 本の命令列で同時に評価する
    std::vector<GArray> Evaluate(const FieldContext& context, const std::vector<FieldPtr>& fields);
    Float4 EvaluateConstant(const FieldPtr& field);

    template <typename T> std::vector<T> EvaluateAs(const FieldContext& context, const FieldPtr& field)
    {
        constexpr SocketType type = std::is_same_v<T, float>     ? SocketType::Float
                                    : std::is_same_v<T, int32_t> ? SocketType::Int
                                    : std::is_same_v<T, uint8_t> ? SocketType::Bool
                                    : std::is_same_v<T, Float3>  ? SocketType::Vector
                                                                 : SocketType::Color;
        auto r = Evaluate(context, {Fields::Convert(field, type)});
        return std::move(std::get<std::vector<T>>(r[0]));
    }
}
