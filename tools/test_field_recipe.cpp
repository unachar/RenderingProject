#ifdef NDEBUG
#error This standalone test requires assertions to be enabled.
#endif

#include "rendering/field/fieldrecipe.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>
#include <locale>
#include <map>
#include <utility>

namespace
{
    using namespace FieldRecipes;

    struct CommaDecimal : std::numpunct<char>
    {
        char do_decimal_point() const override { return ','; }
    };

    void SameMesh(const FieldSurface::Mesh& a, const FieldSurface::Mesh& b)
    {
        assert(a.indices == b.indices && a.vertices.size() == b.vertices.size());
        for (std::size_t i = 0; i < a.vertices.size(); ++i)
        {
            const auto& u = a.vertices[i];
            const auto& v = b.vertices[i];
            assert(u.position.x == v.position.x && u.position.y == v.position.y && u.position.z == v.position.z);
            assert(u.normal.x == v.normal.x && u.normal.y == v.normal.y && u.normal.z == v.normal.z);
        }
    }

    void CheckClosed(const FieldSurface::Mesh& mesh)
    {
        assert(!mesh.vertices.empty() && !mesh.indices.empty() && mesh.indices.size() % 3 == 0);
        std::map<std::pair<unsigned, unsigned>, unsigned> edges;
        for (std::size_t i = 0; i < mesh.indices.size(); i += 3)
        {
            for (unsigned j = 0; j < 3; ++j)
            {
                const auto a = mesh.indices[i + j], b = mesh.indices[i + (j + 1) % 3];
                assert(a < mesh.vertices.size() && b < mesh.vertices.size() && a != b);
                ++edges[std::minmax(a, b)];
            }
        }
        for (const auto& edge : edges)
            assert(edge.second == 2);
    }
}

int main()
{
    using namespace FieldRecipes;
    using FieldPresets::Preset;
    std::size_t changedMeshes = 0;
    for (const auto kind : {Preset::RoundedArch, Preset::CarvedRock, Preset::OrganicRing})
    {
        auto recipe = Recipe{kind};
        FieldSurface::Mesh oldMesh, newMesh;
        assert(FieldPresets::Build(kind, 24, oldMesh) == FieldSurface::Status::Ok);
        assert(Build(recipe, newMesh) == FieldSurface::Status::Ok);
        SameMesh(oldMesh, newMesh);

        // Rigid/scale changes preserve connectivity and evaluate in the same space.
        recipe.Scale = 2.0;
        recipe.YawDegrees = 90.0;
        const Evaluator scaled(recipe);
        assert(Build(recipe, newMesh) == FieldSurface::Status::Ok);
        assert(newMesh.indices == oldMesh.indices);
        const auto b = scaled.WorldBounds();
        for (std::size_t i = 0; i < oldMesh.vertices.size(); ++i)
        {
            const auto p = oldMesh.vertices[i].position;
            const auto q = newMesh.vertices[i].position;
            const auto n = oldMesh.vertices[i].normal;
            const auto m = newMesh.vertices[i].normal;
            assert(std::abs(q.x - 2 * p.z) < 1e-12 && std::abs(q.y - 2 * p.y) < 1e-12 &&
                   std::abs(q.z + 2 * p.x) < 1e-12);
            assert(std::abs(m.x - n.z) < 1e-12 && std::abs(m.y - n.y) < 1e-12 &&
                   std::abs(m.z + n.x) < 1e-12);
            const auto source = FieldPresets::Evaluate(kind, {p.x, p.y, p.z});
            const auto sample = scaled.WorldSample({q.x, q.y, q.z});
            assert(sample.IsValid() && sample.quality == source.quality &&
                   std::abs(sample.value - source.value * 2) < 1e-12);
            assert(q.x > b.min.x && q.x < b.max.x && q.y > b.min.y && q.y < b.max.y &&
                   q.z > b.min.z && q.z < b.max.z);
        }

        for (const double offset : {-0.13, 0.1167890123456789})
        {
            recipe = {kind, 33, 2.4867890123456789, -147.25, offset};
            const auto oldLocale = std::locale::global(std::locale(std::locale::classic(), new CommaDecimal));
            std::string text;
            assert(Serialize(recipe, text) && text.find(',') == std::string::npos);
            std::locale::global(oldLocale);
            Recipe loaded{};
            assert(Parse(text, loaded) == ParseStatus::Ok && loaded == recipe);
            std::string rewritten;
            assert(Serialize(loaded, rewritten) && rewritten == text);

            std::string crlf;
            for (const char ch : text)
            {
                if (ch == '\n')
                    crlf.push_back('\r');
                crlf.push_back(ch);
            }
            assert(Parse(crlf, loaded) == ParseStatus::Ok && loaded == recipe);

            assert(Build(recipe, oldMesh) == FieldSurface::Status::Ok);
            assert(Build(loaded, newMesh) == FieldSurface::Status::Ok);
            SameMesh(oldMesh, newMesh);
            CheckClosed(newMesh);
            const Evaluator eval(loaded);
            double maxResidual = 0.0;
            for (const auto& v : newMesh.vertices)
            {
                const auto p = v.position;
                const auto sample = eval.WorldSample({p.x, p.y, p.z});
                assert(sample.IsValid() && sample.kind == UnifiedField::FieldKind::SignedSurface &&
                       sample.quality == UnifiedField::DistanceQuality::None);
                double unused = 0;
                assert(!sample.ExteriorStepBound(unused));
                maxResidual = std::max(maxResidual, std::abs(sample.value));
            }
            const auto grid = eval.LocalGrid();
            const double diagonal = std::hypot(grid.max.x - grid.min.x, grid.max.y - grid.min.y, grid.max.z - grid.min.z) /
                                    grid.cellsX;
            // Within a tetrahedron edge, linear interpolation of a 1-Lipschitz
            // scalar differs from the evaluated value by at most half the diagonal.
            assert(maxResidual <= 0.5 * diagonal * loaded.Scale + 1e-12);
            ++changedMeshes;
        }
    }

    std::string pristine;
    assert(Serialize(Recipe{}, pristine));
    const Recipe untouched{Preset::OrganicRing, 43, 0.8, 80.0, -0.11};
    Recipe loaded = untouched;
    const auto replace = [&](std::string_view from, std::string_view to) {
        std::string text = pristine;
        const auto at = text.find(from);
        assert(at != std::string::npos);
        text.replace(at, from.size(), to);
        return text;
    };
    const auto reject = [&](std::string_view text, ParseStatus expected) {
        assert(Parse(text, loaded) == expected && loaded == untouched);
    };
    reject("", ParseStatus::Malformed);
    reject(std::string(MaxRecipeBytes + 1, '1'), ParseStatus::TooLarge);
    reject(replace("RP_FIELD_RECIPE 1", "RP_FIELD_RECIPE 2"), ParseStatus::UnsupportedVersion);
    reject(replace("rounded_arch", "planet"), ParseStatus::InvalidParameters);
    reject(replace("cells 24", "cells 15"), ParseStatus::InvalidParameters);
    reject(replace("cells 24", "cells 999999999999"), ParseStatus::Malformed);
    reject(replace("scale 1", "scale nan"), ParseStatus::InvalidParameters);
    reject(replace("scale 1", "scale inf"), ParseStatus::InvalidParameters);
    reject(replace("scale 1", "scale 0"), ParseStatus::InvalidParameters);
    reject(replace("scale 1", "scale 1,5"), ParseStatus::Malformed);
    reject(replace("scale 1", std::string("scale 1\0evil", 12)), ParseStatus::Malformed);
    reject(replace("yaw_deg 0", "yaw_deg 181"), ParseStatus::InvalidParameters);
    reject(replace("iso_offset 0", "iso_offset -0.21"), ParseStatus::InvalidParameters);
    reject(replace("iso_offset 0", ""), ParseStatus::Malformed);
    reject(pristine + "extra 0\n", ParseStatus::Malformed);
    reject(pristine + "scale 1\n", ParseStatus::Malformed);

    Recipe invalid = untouched;
    invalid.Scale = std::numeric_limits<double>::quiet_NaN();
    assert(!Serialize(invalid, pristine) && !pristine.empty());
    assert(!Evaluator(invalid).WorldSample({0, 0, 0}).IsValid());
    FieldSurface::Mesh mesh;
    assert(Build(untouched, mesh) == FieldSurface::Status::Ok && !mesh.indices.empty());
    assert(Build(invalid, mesh) == FieldSurface::Status::InvalidGrid && mesh.indices.empty());
    std::printf("FieldRecipe: unchanged default meshes; %zu edited closed round trips; 16 malformed inputs rejected\n",
                changedMeshes);
}
