#pragma once
#include "rendererstate.h"
#include <memory>

struct StaticMeshData;
struct VGImportSettings;

struct PrimitiveSettings
{
    float Radius = 0.5f;
    float Height = 1.0f;
    float Width = 1.0f;
    float Depth = 1.0f;
    int Segments = 32;
    int Rings = 16;
    int FaceDivisions = 1;
};

class PrimitiveGeometry : protected RendererState
{
  public:
    static void CreateSpriteVertex(const VertexResource& vertexstruct);
    static void CreateObjectVertex(const VertexResource& vertexstruct, const PrimitiveSettings& settings = {});
    static vector<Vertex> BuildPrimitiveVertices(ObjectType type, Color color, const PrimitiveSettings& settings = {});
    static std::shared_ptr<StaticMeshData> BuildStaticMeshData(const vector<Vertex>& vertices, bool buildLods = true,
                                                               const VGImportSettings* customSettings = nullptr);
    static bool UploadVertices(EntityID entity, const vector<Vertex>& vertices, bool buildMeshlets = true);
    static bool UploadVertices(EntityID entity, const vector<Vertex>& vertices,
                               std::shared_ptr<StaticMeshData> prebuiltMesh);
    // チャンク Plane 向けに空間分割されたメッシュレット / VG 階層（16×16 グリッド・64 リーフクラスター）を生成・共有する。
    // 差し替えたときは true を返し、replaced に差し替える前の NaniteMesh を入れる（チャンクをやめたら戻すため）。
    static bool EnsureChunkPlaneMeshlets(EntityID owner, std::shared_ptr<StaticMeshData>* replaced = nullptr);
};
