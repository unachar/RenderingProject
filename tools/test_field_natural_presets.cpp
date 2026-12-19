#ifdef NDEBUG
#error This standalone test requires assertions to be enabled.
#endif

#include "rendering/field/fieldrecipe.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <map>
#include <numeric>
#include <utility>
#include <vector>

namespace
{
    using FieldPresets::Preset;
    using UnifiedField::Vec3;

    static_assert(static_cast<int>(Preset::RoundedArch) == 0);
    static_assert(static_cast<int>(Preset::CarvedRock) == 1);
    static_assert(static_cast<int>(Preset::OrganicRing) == 2);

    double Sample(Preset preset, Vec3 position)
    {
        const auto sample = FieldPresets::Evaluate(preset, position);
        assert(sample.IsValid() && sample.kind == UnifiedField::FieldKind::SignedSurface &&
               sample.quality == UnifiedField::DistanceQuality::None);
        return sample.value;
    }

    void CheckGallery(Vec3 from, Vec3 to)
    {
        constexpr std::array<Vec3, 7> clearance{{{0, 0, 0}, {.24, 0, 0}, {-.24, 0, 0}, {0, .24, 0},
                                                 {0, -.24, 0}, {0, 0, .24}, {0, 0, -.24}}};
        for (unsigned i = 0; i <= 64; ++i)
        {
            const double t = static_cast<double>(i) / 64;
            for (const auto q : clearance)
            {
                assert(Sample(Preset::ProceduralCave, {std::lerp(from.x, to.x, t) + q.x,
                    std::lerp(from.y, to.y, t) + q.y, std::lerp(from.z, to.z, t) + q.z}) > .20);
            }
        }
    }

    void CheckAnalyticSections()
    {
        const Vec3 junction{-.22, .54, -.45}, bend{1.06, .60, .19};
        CheckGallery({-.82, .54, -3.56}, junction);
        CheckGallery(junction, {.54, .70, 3.56});
        CheckGallery(junction, bend);
        CheckGallery(bend, {3.55, .60, .94});
        assert(Sample(Preset::ProceduralCave, {-.22, 1.49, -.45}) < -.12); // Roof.
        assert(Sample(Preset::ProceduralCave, {-.22, -.43, -.45}) < -.12); // Floor.
        assert(Sample(Preset::ProceduralCave, {-1.45, .54, 0.0}) < -.18);  // Side rock.

        // At the same XZ, there's solid above the notch and void below it.
        assert(Sample(Preset::FloatingIsland, {.16, .82, -.30}) < -.10);
        assert(Sample(Preset::FloatingIsland, {.16, .04, -.30}) > .45);
        // Solid behind the cut, plus a tapering root under the island's broad shelf.
        assert(Sample(Preset::FloatingIsland, {.16, .04, .47}) < -.10);
        assert(Sample(Preset::FloatingIsland, {-.47, -.95, .10}) < -.20);
        assert(Sample(Preset::FloatingIsland, {1.50, -.78, .31}) > .50);
    }

    struct Edge
    {
        int Visits = 0, Direction = 0;
    };

    void CheckMesh(const FieldSurface::Mesh& mesh, const FieldSurface::Grid& bounds, int expectedEuler)
    {
        assert(!mesh.vertices.empty() && !mesh.indices.empty() && mesh.indices.size() % 3 == 0);
        // The engine expands each triangle into 3 position/normal/UV/color vertices (12 floats each).
        assert(mesh.indices.size() * 12u * sizeof(float) <= 8u * 1024u * 1024u);
        for (const auto& vertex : mesh.vertices)
        {
            const auto& p = vertex.position;
            const auto& n = vertex.normal;
            assert(p.x > bounds.min.x && p.x < bounds.max.x && p.y > bounds.min.y && p.y < bounds.max.y &&
                   p.z > bounds.min.z && p.z < bounds.max.z);
            assert(std::abs(std::hypot(n.x, n.y, n.z) - 1.0) < 1e-12);
        }

        std::vector<unsigned> parent(mesh.vertices.size());
        std::iota(parent.begin(), parent.end(), 0u);
        const auto find = [&parent](unsigned x) {
            while (x != parent[x])
            {
                parent[x] = parent[parent[x]];
                x = parent[x];
            }
            return x;
        };
        std::map<std::pair<unsigned, unsigned>, Edge> edges;
        double volume6 = 0.0;
        for (std::size_t i = 0; i < mesh.indices.size(); i += 3)
        {
            for (int j = 0; j < 3; ++j)
            {
                const auto a = mesh.indices[i + j], b = mesh.indices[i + (j + 1) % 3];
                assert(a < mesh.vertices.size() && b < mesh.vertices.size() && a != b);
                auto& edge = edges[std::minmax(a, b)];
                ++edge.Visits;
                edge.Direction += a < b ? 1 : -1;
                parent[find(a)] = find(b);
            }
            const auto a = mesh.vertices[mesh.indices[i]].position;
            const auto b = mesh.vertices[mesh.indices[i + 1]].position;
            const auto c = mesh.vertices[mesh.indices[i + 2]].position;
            volume6 += a.x * (b.y * c.z - b.z * c.y) +
                       a.y * (b.z * c.x - b.x * c.z) +
                       a.z * (b.x * c.y - b.y * c.x);
        }
        const auto shell = find(0);
        for (unsigned i = 1; i < parent.size(); ++i)
            assert(find(i) == shell);
        for (const auto& entry : edges)
            assert(entry.second.Visits == 2 && entry.second.Direction == 0);
        assert(std::isfinite(volume6) && volume6 > 1.0);
        const auto euler = static_cast<int>(mesh.vertices.size()) - static_cast<int>(edges.size()) +
                           static_cast<int>(mesh.indices.size() / 3);
        assert(euler == expectedEuler);
    }
}

int main()
{
    using namespace FieldRecipes;
    CheckAnalyticSections();

    assert(FieldRecipes::Slug(Preset::ProceduralCave) == "procedural_cave");
    assert(FieldRecipes::Slug(Preset::FloatingIsland) == "floating_island");
    assert(FieldRecipes::Slug(Preset::WeatheredRock) == "weathered_rock");
    const auto rock = FieldPresets::Evaluate(Preset::WeatheredRock, {0.12, 0.91, -0.18});
    assert(rock.IsValid() && rock.value < -.7 && rock.quality == UnifiedField::DistanceQuality::None);
    assert(!FieldPresets::Evaluate(Preset::WeatheredRock, {NAN, 0, 0}).IsValid());
    assert(FieldPresets::Evaluate(Preset::WeatheredRock, {1e20, 0, 0}).IsValid());
    unsigned protrusions = 0, incisions = 0;
    for (int k = 0; k < 96; ++k)
    {
        const double angle = k * (2 * std::numbers::pi / 96.0);
        const auto p = Vec3{.12 + 1.61 * std::cos(angle), .91, -.18 + 1.19 * std::sin(angle)};
        const auto value = FieldPresets::Evaluate(Preset::WeatheredRock, p).value;
        protrusions += value < -.04;
        incisions += value > .04;
    }
    assert(protrusions > 3 && incisions > 3); // Not a uniformly enlarged primitive.
    for (const auto preset : {Preset::ProceduralCave, Preset::FloatingIsland, Preset::WeatheredRock})
    {
        // A single shell with three portals meeting as a Y has genus 2;
        // the floating island's blind alcove does not add a handle.
        const int euler = preset == Preset::ProceduralCave ? -2 : 2;
        std::size_t maxDefaultTriangles = 0;
        for (const int cells : {16, 24, 32, 40, 48})
        {
            FieldSurface::Mesh mesh;
            const Recipe recipe{preset, cells};
            assert(FieldPresets::Build(preset, static_cast<unsigned>(cells), mesh) == FieldSurface::Status::Ok);
            CheckMesh(mesh, Evaluator(recipe).LocalGrid(), euler);
            maxDefaultTriangles = (std::max)(maxDefaultTriangles, mesh.indices.size() / 3);
        }

        std::size_t maxEditedBytes = 0;
        for (const auto offset : {MinIsoOffset, MaxIsoOffset})
        {
            const Recipe edited{preset, MaxCells, 1.37, 31.5, offset};
            std::string text;
            Recipe loaded;
            assert(Serialize(edited, text) && text.starts_with("RP_FIELD_RECIPE 1\n"));
            assert(Parse(text, loaded) == ParseStatus::Ok && loaded == edited);
            FieldSurface::Mesh a, b;
            assert(Build(edited, a) == FieldSurface::Status::Ok && Build(loaded, b) == FieldSurface::Status::Ok);
            assert(a.indices == b.indices && a.vertices.size() == b.vertices.size());
            for (std::size_t i = 0; i < a.vertices.size(); ++i)
            {
                const auto& u = a.vertices[i];
                const auto& v = b.vertices[i];
                assert(u.position.x == v.position.x && u.position.y == v.position.y && u.position.z == v.position.z);
                assert(u.normal.x == v.normal.x && u.normal.y == v.normal.y && u.normal.z == v.normal.z);
            }
            CheckMesh(b, Evaluator(loaded).WorldBounds(), euler);
            maxEditedBytes = (std::max)(maxEditedBytes, b.indices.size() * 12u * sizeof(float));
        }
        std::printf("%s: closed, oriented, connected; %zu max default triangles; max edited VB %zu bytes\n",
                    FieldPresets::Name(preset), maxDefaultTriangles, maxEditedBytes);
    }
}
