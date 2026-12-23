#pragma once
// 評価結果を描画できる形（三角形リスト + インスタンス行列）にまとめる。エンジンと Vulkan プレビューの共通部分
#include "geometryset.h"

namespace GeoNodes
{
    struct RenderVertex // エンジンの Vertex / StaticModelVertex と同じ 48 バイト
    {
        Float3 Position, Normal;
        Float2 Uv;
        Float4 Color{1, 1, 1, 1};
    };
    static_assert(sizeof(RenderVertex) == 48);

    // 組み込みマテリアル（"builtin:Rock" など）。アセットを用意しなくても見た目を確認できる
    struct BuiltinMaterial
    {
        const char* Name;
        Float4 Color;
        float Roughness, Metallic;
        Float3 Emissive;
        float EmissiveIntensity;
    };
    const std::vector<BuiltinMaterial>& BuiltinMaterials();
    const BuiltinMaterial* FindBuiltinMaterial(const std::string& name); // "builtin:" 付きの名前

    struct RenderPart
    {
        std::string Material;
        std::vector<RenderVertex> Vertices;
        Bounds Box;
        std::vector<Matrix> Transforms;  // インスタンス。直接描くメッシュでは単位行列 1 個
        std::vector<Float4> Colors;      // インスタンスごとの色（無ければ空）
        std::vector<int32_t> Ids;
        bool Instanced = false;
        std::string Asset;               // エンジンのアセットを参照するインスタンス（Vertices は空）
        uint64_t GeometryHash = 0;       // 頂点だけのハッシュ。変わっていなければ再転送しない
    };

    struct RenderOutput
    {
        std::vector<RenderPart> Parts;
        std::shared_ptr<const Sdf> SdfData;       // 直接描く距離場
        std::shared_ptr<const Volume> VolumeData; // 直接描く密度
        size_t Triangles = 0, DrawnTriangles = 0, Instances = 0;
        std::vector<std::string> Warnings;
    };

    struct OutputSettings
    {
        size_t MaxVertices = 24'000'000; // 1 つの部品の頂点数の上限
        bool ShowPoints = false;         // 点と線を小さな形で表示する（Viewer 用）
        std::string ColorAttribute;      // 指定すると、この属性を色にして表示する（Viewer 用）
    };
    RenderOutput BuildRenderOutput(const GeometrySet& geometry, const OutputSettings& settings = {});
}
