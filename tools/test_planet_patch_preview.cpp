// CPU-only regression for the fixed Earth-scale display mesh and its shared seam.
#include "rendering/field/planetpatchpreview.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <map>

namespace
{
    void Check(bool ok, const char* label)
    {
        if (!ok)
        {
            std::cerr << label << '\n';
            std::exit(EXIT_FAILURE);
        }
    }

    // The renderer receives floats. Position and smooth-normal equality is required
    // at that precision (not just within an epsilon in the double source).
    using Point = std::array<float, 5>;
    using Edge = std::pair<Point, Point>;
    using Edges = std::map<Edge, int>;

    Point SeamPoint(const FieldSurface::Vertex& vertex)
    {
        return {float(vertex.position.y), float(vertex.position.z), float(vertex.normal.x),
                float(vertex.normal.y), float(vertex.normal.z)};
    }

    void Record(Edges& edges, Point a, Point b)
    {
        Check(a != b, "Collapsed seam edge");
        if (b < a)
            edges[{b, a}]--;
        else
            edges[{a, b}]++;
    }
}

int main()
{
    namespace Preview = UnifiedField::PlanetPatchPreview;
    FieldSurface::Mesh mesh;
    Check(Preview::Build(mesh) == FieldSurface::Status::Ok, "Preview build");
    Check(!mesh.vertices.empty() && mesh.indices.size() % 3 == 0, "Preview topology");
    Check(mesh.indices.size() * (12 * sizeof(float)) < 8u * 1024u * 1024u, "Expanded VB budget");

    double minY = 1.0, maxY = -1.0;
    for (const auto& vertex : mesh.vertices)
    {
        const auto p = vertex.position;
        const auto n = vertex.normal;
        Check(std::abs(p.x) <= 4.000001 && std::abs(p.z) <= 2.000001 && std::abs(p.y) < 2.0, "Local bounds");
        Check(n.y > 0.0 && std::abs(std::hypot(n.x, n.y, n.z) - 1.0) < 1e-6, "Y-up normals");
        minY = (std::min)(minY, p.y);
        maxY = (std::max)(maxY, p.y);
    }
    Check(maxY - minY > 0.3, "Visible nonflat mountain relief");
    Edges left, right;
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3)
    {
        const auto a = mesh.indices[i], b = mesh.indices[i + 1], c = mesh.indices[i + 2];
        Check(a < mesh.vertices.size() && b < mesh.vertices.size() && c < mesh.vertices.size(), "Bad index");
        const auto p = mesh.vertices[a].position, q = mesh.vertices[b].position, r = mesh.vertices[c].position;
        const double up = (q.z - p.z) * (r.x - p.x) - (q.x - p.x) * (r.z - p.z);
        Check(up > 0.0, "Wrong winding after Y-up conversion");
        const bool negative = p.x < 0.0 || q.x < 0.0 || r.x < 0.0;
        const bool positive = p.x > 0.0 || q.x > 0.0 || r.x > 0.0;
        Check(positive != negative, "Both tiles must meet without overlapping at the fixed seam");
        const std::array indices{a, b, c, a};
        for (int edge = 0; edge < 3; ++edge)
        {
            const auto& start = mesh.vertices[indices[edge]];
            const auto& end = mesh.vertices[indices[edge + 1]];
            if (start.position.x == 0.0 && end.position.x == 0.0 &&
                SeamPoint(start) != SeamPoint(end))
                Record(negative ? left : right, SeamPoint(start), SeamPoint(end));
        }
    }
    Check(left.size() > 20 && left.size() == right.size(), "Missing tile boundary");
    for (const auto& [edge, n] : left)
    {
        const auto opposite = right.find(edge);
        Check(opposite != right.end() && std::abs(n) == 1 && n == -opposite->second,
              "Boundary float coordinates, normals, topology or winding mismatch");
    }

    // A bad source must not partially replace the already-assembled destination.
    auto source = UnifiedField::PlanetPatch::Result{};
    source.mesh.vertices = {{{0, 0, 0}, {1, 0, 0}}, {{0, 1, 0}, {1, 0, 0}}, {{0, 0, 1}, {1, 0, 0}}};
    source.mesh.indices = {0, 1, 3};
    const auto count = mesh.vertices.size(), indices = mesh.indices.size();
    Check(Preview::Detail::Append(mesh, source) == FieldSurface::Status::InvalidSample, "Bad source index");
    Check(mesh.vertices.size() == count && mesh.indices.size() == indices, "Bad index modified destination");
    source.mesh.indices[2] = 2;
    source.mesh.vertices.back().normal.x = std::numeric_limits<double>::infinity();
    Check(Preview::Detail::Append(mesh, source) == FieldSurface::Status::InvalidSample, "Nonfinite normal");
    Check(mesh.vertices.size() == count && mesh.indices.size() == indices, "Bad normal modified destination");

    constexpr double side = 32 * 512.0;
    Check(2.0 * side / Preview::MetresPerWorldUnit == 8.0, "Terrain width/rescale changed");
    std::cout << "Planet patch preview: " << mesh.indices.size() / 3 << " triangles, "
              << left.size() << " matched float seam edges, " << (maxY - minY) * Preview::MetresPerWorldUnit
              << " m relief (CPU only).\n";
}
