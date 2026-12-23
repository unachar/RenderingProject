#pragma once
// ノードの実装で共有する補助
#include "graphevaluator.h"
#include <numeric>

namespace GeoNodes
{
    inline std::vector<uint8_t> EvaluateMask(const FieldContext& context, const FieldPtr& field) { return EvaluateAs<uint8_t>(context, field); }

    // 新しい要素がどの元要素から来たかの対応表で、属性ごとメッシュを組み直す
    struct MeshRebuild
    {
        std::vector<Float3> Positions;
        std::vector<int32_t> Corners, Offsets{0};
        std::vector<int32_t> VertexSource, FaceSource, CornerSource;

        void EndFace(int32_t source) { Offsets.push_back(static_cast<int32_t>(Corners.size())), FaceSource.push_back(source); }
        Mesh Finish(const Mesh& source)
        {
            Mesh out;
            for (const auto& a : source.Attributes.All())
                if (a.On == Domain::Point)
                    out.Attributes.Set(a.Name, a.On, Gather(*a.Data, VertexSource));
                else if (a.On == Domain::Face)
                    out.Attributes.Set(a.Name, a.On, Gather(*a.Data, FaceSource));
                else if (a.On == Domain::Corner)
                    out.Attributes.Set(a.Name, a.On, Gather(*a.Data, CornerSource));
            out.Positions.Set(std::move(Positions)), out.CornerVerts.Set(std::move(Corners)), out.FaceOffsets.Set(std::move(Offsets));
            out.SmoothShade = source.SmoothShade;
            return out;
        }
    };

    // Set Position の本体。Displacement などと共有する
    void SetPositions(GeometrySet& geometry, const FieldPtr& selection, const FieldPtr& position, const FieldPtr& offset);

    // 上流にメッシュが要るノードの入力。SDF だけの形状には変換ノードを案内する
    inline bool RequireMesh(ExecContext& c, const GeometrySet& g)
    {
        if (g.MeshData)
            return true;
        if (g.SdfData)
            c.Warn("SDF はメッシュではありません。先に SDF to Mesh を通してください");
        else if (g.InstanceData)
            c.Warn("インスタンスのままでは加工できません。先に Realize Instances を通してください");
        return false;
    }
    inline bool CheckBudget(ExecContext& c, size_t count, size_t limit, const char* what)
    {
        if (count <= limit)
            return true;
        c.Error(std::string(what) + " が上限を超えます（" + std::to_string(count) + " / " + std::to_string(limit) + "）");
        return false;
    }
}
