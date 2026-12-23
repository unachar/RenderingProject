#pragma once
// 陰関数の木。負が内側。評価は必ず Program（命令列）を通すので、CPU のメッシュ化と GPU の描画で形が一致する。
#include "geometryfield.h"

namespace GeoNodes
{
    class SdfNode
    {
      public:
        enum class Op : uint8_t
        {
            Sphere, Box, Capsule, Torus, Cylinder, Plane, // 葉
            Union, Intersect, Subtract,                   // 2 入力
            Transform, Repeat, Twist, Bend,               // 座標の変形
            Displace,                                     // 距離に Field を足す
            Offset, Shell,                                // 膨張 / 殻
            Grid,                                         // 格子
            Custom                                        // 位置だけに依存する Field をそのまま距離とみなす
        };
        Op What = Op::Sphere;
        std::array<float, 12> P{};
        SdfPtr A, B;
        FieldPtr Field;
        std::shared_ptr<const Volume> GridData;
        // レイマーチの 1 歩に掛ける係数。変形で勾配が 1 を超えるほど小さくする（真の下界の保証ではなく推定値）
        float StepScale = 1;
        uint64_t Hash = 0;

        static SdfPtr Leaf(Op op, std::initializer_list<float> parameters);
        static SdfPtr Combine(Op op, const SdfPtr& a, const SdfPtr& b, float smooth);
        static SdfPtr Transform(const SdfPtr& a, const Matrix& matrix);
        static SdfPtr Warp(Op op, const SdfPtr& a, std::initializer_list<float> parameters, float stepScale);
        static SdfPtr Displace(const SdfPtr& a, const FieldPtr& field, float stepScale);
        static SdfPtr FromGrid(const std::shared_ptr<const Volume>& grid);
        static SdfPtr FromField(const FieldPtr& field, float stepScale);
        static SdfPtr Offset(const SdfPtr& a, float distance);
        static SdfPtr Shell(const SdfPtr& a, float thickness);
    };

    Program CompileSdf(const SdfPtr& root);

    struct SurfaceSettings
    {
        float VoxelSize = 0.1f;
        float Threshold = 0;
        bool Sharp = false;        // Dual Contouring（角を残す）。false は Surface Nets
        size_t MaxCells = 256u * 256u * 256u;
        // 距離の信頼度（SdfNode::StepScale）。0 より大きいと、表面から十分離れた塊の計算を省く
        float StepScale = 0;
    };
    // 格子の符号変化から四角形メッシュを作る。上限を超えると VoxelSize を広げ、actual に実際の値を返す
    Mesh ExtractSurface(const Program& distance, const Bounds& box, const SurfaceSettings& settings, float& actual);
    Mesh ExtractSurface(const Volume& volume, float threshold);
    // 閉じたメッシュを距離格子にする。符号は面の巻き数で決める（多少の穴や自己交差に耐える）
    Volume MeshToDistance(const Mesh& mesh, float voxelSize, float band, float& actual);
    // 位置だけに依存する Field を格子へ書き込む
    Volume RasterizeField(const FieldPtr& field, const Bounds& box, float voxelSize, float& actual);

    // 三角形の BVH（最近点探索）。Proximity / Mesh to SDF / Sample Nearest Surface が使う
    class TriangleTree
    {
      public:
        explicit TriangleTree(const Mesh& mesh);
        struct Hit
        {
            float Distance2 = (std::numeric_limits<float>::max)();
            Float3 Position;
            Float3 Barycentric;
            int32_t Triangle = -1;
        };
        Hit Nearest(const Float3& p, float maxDistance2 = (std::numeric_limits<float>::max)()) const;
        // 一般化巻き数（閉じた面の内側で約 1）。遠い塊は双極子で近似する
        float WindingNumber(const Float3& p) const;
        const Mesh& Triangles() const { return m_Mesh; }
        bool Empty() const { return m_Nodes.empty(); }

      private:
        struct Node
        {
            Bounds Box;
            int32_t Left = -1, Right = -1; // 葉では -1
            int32_t Begin = 0, End = 0;
            Float3 Dipole, Center;         // 面積ベクトルの和と面積重心
            float Radius = 0;
        };
        int32_t Build(int32_t begin, int32_t end);
        Mesh m_Mesh;
        std::vector<int32_t> m_Order;
        std::vector<Node> m_Nodes;
    };

    // 点の k 近傍探索（格子ハッシュ）
    class PointGrid
    {
      public:
        PointGrid(const std::vector<Float3>& points, float cellSize);
        // radius 以内の点を visit(index, distance2) に渡す
        template <typename F> void Visit(const Float3& p, float radius, const F& visit) const
        {
            const int r = static_cast<int>(std::ceil(radius / m_Cell));
            const int cx = Cell(p.x), cy = Cell(p.y), cz = Cell(p.z);
            for (int z = cz - r; z <= cz + r; ++z)
                for (int y = cy - r; y <= cy + r; ++y)
                    for (int x = cx - r; x <= cx + r; ++x)
                        for (int32_t i = m_Head[Slot(x, y, z)]; i >= 0; i = m_Next[i])
                        {
                            const Float3& q = m_Points[i];
                            // 別のセルが同じスロットに入ることがあるので、セル番号も確かめる
                            if (Cell(q.x) != x || Cell(q.y) != y || Cell(q.z) != z)
                                continue;
                            const Float3 d = q - p;
                            const float d2 = Dot(d, d);
                            if (d2 <= radius * radius)
                                visit(i, d2);
                        }
        }
        int32_t Nearest(const Float3& p, float& distance2) const;

      private:
        int Cell(float v) const { return static_cast<int>(std::floor(std::clamp(v / m_Cell, -1e9f, 1e9f))); }
        size_t Slot(int x, int y, int z) const
        {
            return HashU32(static_cast<uint32_t>(x), static_cast<uint32_t>(y), static_cast<uint32_t>(z)) & (m_Head.size() - 1);
        }
        const std::vector<Float3>& m_Points;
        float m_Cell;
        std::vector<int32_t> m_Head, m_Next;
        Bounds m_Box;
    };
}
