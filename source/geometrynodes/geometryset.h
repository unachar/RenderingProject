#pragma once
// GeometrySet：メッシュ・点群・カーブ・インスタンス・SDF・ボリュームを 1 つの値として持ち運ぶ。
// 各コンポーネントは shared_ptr<const T> で共有し、書き込むときだけ複製する（配列も CowArray で共有）。
#include "geotypes.h"

namespace GeoNodes
{
    struct Attribute
    {
        std::string Name;
        Domain On = Domain::Point;
        std::shared_ptr<const GArray> Data;

        SocketType Type() const { return ArrayType(*Data); }
    };

    class AttributeSet
    {
      public:
        const Attribute* Find(const std::string& name) const;
        void Set(const std::string& name, Domain domain, GArray data);
        void Set(const std::string& name, Domain domain, std::shared_ptr<const GArray> data);
        bool Remove(const std::string& name);
        const std::vector<Attribute>& All() const { return m_Items; }
        size_t Bytes() const;

      private:
        std::vector<Attribute> m_Items;
    };

    struct Edge
    {
        int32_t A = 0, B = 0;
    };

    // 多角形メッシュ。面 f の角は [FaceOffsets[f], FaceOffsets[f+1])
    class Mesh
    {
      public:
        CowArray<Float3> Positions;
        CowArray<int32_t> CornerVerts;
        CowArray<int32_t> FaceOffsets; // 面数 + 1（面が無ければ空）
        AttributeSet Attributes;
        // 規則格子のとき、頂点の並びは x + z * GridX。トポロジーを変える処理で 0 に戻す（地形の侵食が使う）
        int32_t GridX = 0, GridZ = 0;
        bool SmoothShade = false;

        size_t VertexCount() const { return Positions.Size(); }
        size_t FaceCount() const { return FaceOffsets.Size() ? FaceOffsets.Size() - 1 : 0; }
        size_t CornerCount() const { return CornerVerts.Size(); }
        size_t TriangleCount() const { return CornerCount() >= 2 * FaceCount() ? CornerCount() - 2 * FaceCount() : 0; }

        struct Topology // 位置に依存しない派生データ
        {
            std::vector<Edge> Edges;
            std::vector<int32_t> CornerEdges;  // 角 c → c と次の角を結ぶ辺
            std::vector<int32_t> CornerFaces;  // 角 c → 面
        };
        const Topology& Topo() const;                      // 初回に作る（スレッドセーフ）
        const std::vector<Float3>& FaceNormals() const;
        const std::vector<Float3>& VertexNormals() const;  // 角度で重み付け
        void InvalidateTopology();
        void InvalidateNormals();

        size_t DomainSize(Domain d) const;
        Float3 FaceCenter(size_t f) const;
        Bounds ComputeBounds() const;
        size_t Bytes() const;
        bool Validate(std::string& error) const;

        void AddFace(std::initializer_list<int32_t> verts); // 構築用（遅い）。大量の面は配列を直接作る
        static Mesh FromTriangles(std::vector<Float3>&& positions, std::vector<int32_t>&& indices);

      private:
        mutable std::shared_ptr<const Topology> m_Topology;
        mutable std::shared_ptr<const std::vector<Float3>> m_FaceNormals, m_VertexNormals;
    };

    struct PointCloud
    {
        CowArray<Float3> Positions;
        AttributeSet Attributes; // "radius", "normal", "rotation", "id" は組み込みの意味を持つ

        size_t DomainSize(Domain d) const { return d == Domain::Point ? Positions.Size() : 0; }
    };

    struct Curves
    {
        CowArray<Float3> Positions;
        CowArray<int32_t> SplineOffsets; // 本数 + 1
        CowArray<uint8_t> Cyclic;
        AttributeSet Attributes; // Point / Spline

        size_t SplineCount() const { return SplineOffsets.Size() ? SplineOffsets.Size() - 1 : 0; }
        size_t DomainSize(Domain d) const
        {
            return d == Domain::Point ? Positions.Size() : (d == Domain::Spline ? SplineCount() : 0);
        }
        std::vector<Float3> Tangents() const;
    };

    class GeometrySet;

    // インスタンスの参照先：別の GeometrySet か、エンジン側のアセット（パス / エンティティ名）
    struct Prototype
    {
        std::shared_ptr<const GeometrySet> Geometry;
        std::string Asset;

        bool operator==(const Prototype& o) const { return Geometry == o.Geometry && Asset == o.Asset; }
    };

    struct Instances
    {
        std::vector<Prototype> Prototypes;
        CowArray<int32_t> PrototypeIndex;
        CowArray<Matrix> Transforms;
        AttributeSet Attributes;

        size_t Count() const { return Transforms.Size(); }
        size_t DomainSize(Domain d) const { return d == Domain::Instance ? Count() : 0; }
        int32_t AddPrototype(const Prototype& p);
    };

    class SdfNode; // geometrysdf.h
    using SdfPtr = std::shared_ptr<const SdfNode>;

    struct Sdf
    {
        SdfPtr Root;
        Bounds Box;
        std::string Material;
    };

    // 密なボクセル格子。値は格子点に置く（負なら内側、の SDF ではなく密度。Background は範囲外の値）
    struct Volume
    {
        int32_t Nx = 0, Ny = 0, Nz = 0;
        Float3 Origin;
        float VoxelSize = 0.1f;
        float Background = 0;
        CowArray<float> Values;
        std::string Material;

        size_t Count() const { return static_cast<size_t>(Nx) * Ny * Nz; }
        size_t Index(int x, int y, int z) const
        {
            return static_cast<size_t>(x) + static_cast<size_t>(Nx) * (y + static_cast<size_t>(Ny) * z);
        }
        Float3 Position(size_t i) const
        {
            const int x = static_cast<int>(i % Nx), y = static_cast<int>(i / Nx % Ny),
                      z = static_cast<int>(i / (static_cast<size_t>(Nx) * Ny));
            return Origin + Float3(float(x), float(y), float(z)) * VoxelSize;
        }
        float Sample(const Float3& p) const; // 三線形補間
        Float3 Gradient(const Float3& p) const;
        Bounds Box() const
        {
            Bounds b;
            b.Add(Origin);
            b.Add(Origin + Float3(float(Nx - 1), float(Ny - 1), float(Nz - 1)) * VoxelSize);
            return b;
        }
    };

    class GeometrySet
    {
      public:
        std::shared_ptr<const Mesh> MeshData;
        std::shared_ptr<const PointCloud> Points;
        std::shared_ptr<const Curves> CurveData;
        std::shared_ptr<const GeoNodes::Instances> InstanceData;
        std::shared_ptr<const Sdf> SdfData;
        std::shared_ptr<const Volume> VolumeData;
        // マテリアル名（アセットパス）。面属性 "material_index" がこの表を指す
        std::vector<std::string> Materials;

        bool Empty() const
        {
            return !MeshData && !Points && !CurveData && !InstanceData && !SdfData && !VolumeData;
        }
        Mesh& WriteMesh() { return Write(MeshData); }
        PointCloud& WritePoints() { return Write(Points); }
        Curves& WriteCurves() { return Write(CurveData); }
        GeoNodes::Instances& WriteInstances() { return Write(InstanceData); }
        void Set(Mesh&& m) { MeshData = std::make_shared<Mesh>(std::move(m)); }
        void Set(PointCloud&& p) { Points = std::make_shared<PointCloud>(std::move(p)); }
        void Set(Curves&& c) { CurveData = std::make_shared<Curves>(std::move(c)); }
        void Set(GeoNodes::Instances&& i) { InstanceData = std::make_shared<GeoNodes::Instances>(std::move(i)); }
        void Set(Volume&& v) { VolumeData = std::make_shared<Volume>(std::move(v)); }

        int32_t MaterialSlot(const std::string& name);
        Bounds ComputeBounds(bool includeInstances = true) const;
        size_t Bytes() const;

        struct Stats
        {
            size_t Vertices = 0, Faces = 0, Triangles = 0, Points = 0, Splines = 0, CurvePoints = 0, Instances = 0;
            size_t RealizedTriangles = 0; // インスタンスを展開した場合の三角形数
            size_t Voxels = 0;
            bool HasSdf = false;
        };
        Stats ComputeStats() const;

      private:
        template <typename T> static T& Write(std::shared_ptr<const T>& p)
        {
            // キャッシュと共有中の値は書き換えない。唯一の所有者でも const で作られていないので cast は安全
            if (!p)
                p = std::make_shared<T>();
            else if (p.use_count() > 1)
                p = std::make_shared<T>(*p);
            return const_cast<T&>(*p);
        }
    };
    using GeometryPtr = std::shared_ptr<const GeometrySet>;

    // ---- まとめて処理する補助
    GeometrySet Transformed(const GeometrySet& geometry, const Matrix& matrix);
    GeometrySet Join(const std::vector<GeometrySet>& parts);
    // インスタンスを実体にする。maxTriangles を超えたら false（geometry は変更しない）
    bool RealizeInstances(GeometrySet& geometry, size_t maxTriangles, std::string& error);
    // 指定ドメインの要素を残す（keep[i] != 0）。属性も一緒に詰める
    Mesh FilterMeshFaces(const Mesh& mesh, const std::vector<uint8_t>& keepFace);
    Mesh FilterMeshVertices(const Mesh& mesh, const std::vector<uint8_t>& keepVertex);
    PointCloud FilterPoints(const PointCloud& points, const std::vector<uint8_t>& keep);
    Instances FilterInstances(const Instances& instances, const std::vector<uint8_t>& keep);
    Mesh Triangulated(const Mesh& mesh);
    // 属性配列の要素を並べ替える（gather）
    GArray Gather(const GArray& source, const std::vector<int32_t>& indices);
    // ドメイン変換。規則は architecture.md の「ドメイン変換」を参照
    GArray AdaptDomain(const Mesh& mesh, const GArray& source, Domain from, Domain to);
    GArray AdaptDomain(const Curves& curves, const GArray& source, Domain from, Domain to);
}
