#include "rendering/field/fieldcore.h"
#include "rendering/field/fieldmeshreadback.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

namespace R = UnifiedField::FieldMeshReadback;
namespace B = UnifiedField::FieldMeshBudget;
namespace F = FieldSurface;
using S = R::Status;
static unsigned checks;
static void Check(bool condition, int line)
{
    ++checks;
    if (!condition)
    {
        std::fprintf(stderr, "field_mesh_readback: failure at line %d\n", line);
        std::exit(EXIT_FAILURE);
    }
}
#define CHECK(condition) Check((condition), __LINE__)

int main()
{
    // Captured from the real classify -> scan -> emit -> scan -> compact
    // HLSL on llvmpipe (Vulkan 1.4.305), one cell sampling x - 0.5.
    // This fixture is just the first 8 verified packed records, no padding.
    constexpr B::TriangleRecord oracle[]{
        {{0.5,0,0,1},{0.5,0.5,0,1},{0.5,0.5,0.5,1}},
        {{0.5,0,0,1},{0.5,0.5,0.5,1},{0.5,0,0.5,1}},
        {{0.5,0.5,0,1},{0.5,1,0.5,1},{0.5,0.5,0.5,1}},
        {{0.5,0.5,0,1},{0.5,1,0,1},{0.5,1,0.5,1}},
        {{0.5,0.5,0.5,1},{0.5,1,0.5,1},{0.5,1,1,1}},
        {{0.5,0,0.5,1},{0.5,0.5,0.5,1},{0.5,0.5,1,1}},
        {{0.5,0,0.5,1},{0.5,0.5,1,1},{0.5,0,1,1}},
        {{0.5,0.5,0.5,1},{0.5,1,1,1},{0.5,0.5,1,1}}};
    alignas(16) std::array<unsigned char, sizeof(oracle) + 1> unaligned{};
    std::memcpy(unaligned.data() + 1, oracle, sizeof(oracle));
    const R::PackedView captured{unaligned.data() + 1, sizeof(oracle), 48, 8};
    const F::Grid grid{{-4, -2, 6}, {4, 4, 9}, 1, 1, 1};
    const auto sample = [](F::Vec3 p) { return p.x; };
    F::Mesh converted, production;
    R::Statistics stats;
    CHECK(F::Extract(grid, sample, production) == F::Status::Ok && production.indices.size() == 24);
    CHECK(R::Decode(grid, captured, sample, converted, stats) == S::Ok);
    CHECK(converted.indices.size() == 24 && converted.vertices.size() == 24);
    CHECK(stats.readbackBytes == sizeof(oracle) && stats.previousMeshBytes == 0);
    CHECK(stats.decodedMeshBytes == 24 * (sizeof(F::Vertex) + sizeof(std::uint32_t)));
    CHECK(stats.normalScratchBytes == 24 * sizeof(std::uint32_t));
    CHECK(stats.peakBytes == stats.readbackBytes + stats.decodedMeshBytes + stats.normalScratchBytes);

    const auto equal = [](F::Vec3 a, F::Vec3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; };
    for (unsigned i = 0; i < 8; ++i)
    {
        const auto& rec = oracle[i];
        const std::array<float, 4> points[]{rec.a, rec.b, rec.c};
        for (unsigned k = 0; k < 3; ++k)
        {
            CHECK(converted.indices[3*i+k] == 3*i+k);
            const auto& vertex = converted.vertices[3*i+k];
            CHECK(equal(vertex.position, {0, -2 + 6.0 * points[k][1], 6 + 3.0 * points[k][2]}));
            CHECK(equal(vertex.normal, {1, 0, 0}));
        }
        // Production CPU may cyclically rotate a face's vertices. Its winding
        // and its sequence of triangles must still match the captured GPU order.
        bool matched = false;
        for (unsigned shift = 0; shift < 3; ++shift)
        {
            bool same = true;
            for (unsigned k = 0; k < 3; ++k)
            {
                const auto& a = converted.vertices[3*i+k];
                const auto& b = production.vertices[production.indices[3*i+(k+shift)%3]];
                same = same && equal(a.position, b.position) && equal(a.normal, b.normal);
            }
            matched = matched || same;
        }
        CHECK(matched);
    }

    const auto baseline = stats;
    const std::uint64_t held = converted.vertices.capacity() * sizeof(F::Vertex) +
                               converted.indices.capacity() * sizeof(std::uint32_t);
    const auto preserved = [&]()
    {
        return converted.vertices.size() == 24 && converted.indices.size() == 24 &&
               equal(converted.vertices[0].position, {0, -2, 6}) && stats.peakBytes == baseline.peakBytes;
    };
    auto bad = captured;
    bad.stride = 47;
    CHECK(R::Decode(grid, bad, sample, converted, stats) == S::InvalidReadback);
    bad = captured; --bad.bytes;
    CHECK(R::Decode(grid, bad, sample, converted, stats) == S::InvalidReadback);
    bad = captured; ++bad.bytes;
    CHECK(R::Decode(grid, bad, sample, converted, stats) == S::InvalidReadback);
    bad = captured; bad.data = nullptr;
    CHECK(R::Decode(grid, bad, sample, converted, stats) == S::InvalidReadback);
    bad = captured; bad.triangles = (std::numeric_limits<std::uint32_t>::max)();
    CHECK(R::Decode(grid, bad, sample, converted, stats) == S::LimitExceeded);
    CHECK(R::Decode({{}, {}, 1, 1, 1}, captured, sample, converted, stats) == S::InvalidGrid);
    CHECK(R::Decode({{}, {1, 1, 1}, 0, 1, 1}, captured, sample, converted, stats) == S::InvalidGrid);
    CHECK(R::Decode(grid, captured, [](F::Vec3) { return std::numeric_limits<double>::quiet_NaN(); },
                    converted, stats) == S::InvalidSample);
    CHECK(preserved());

    std::array<B::TriangleRecord, 8> corrupt;
    std::copy_n(oracle, 8, corrupt.begin());
    const R::PackedView corrupted{corrupt.data(), sizeof(corrupt), 48, 8};
    // Reject a single unwritten/prefilled record in an otherwise valid batch.
    corrupt.back() = {};
    CHECK(R::Decode(grid, corrupted, sample, converted, stats) == S::InvalidTriangle);
    corrupt.back() = oracle[7];
    corrupt.back().b[0] = std::numeric_limits<float>::quiet_NaN();
    CHECK(R::Decode(grid, corrupted, sample, converted, stats) == S::InvalidTriangle);
    corrupt.back() = oracle[7];
    corrupt.back().b[0] = std::numeric_limits<float>::infinity();
    CHECK(R::Decode(grid, corrupted, sample, converted, stats) == S::InvalidTriangle);
    corrupt.back() = oracle[7];
    corrupt.back().b[0] = 1.01f;
    CHECK(R::Decode(grid, corrupted, sample, converted, stats) == S::InvalidTriangle);
    corrupt.back() = oracle[7];
    corrupt.back().a[0] = -0.001f;
    CHECK(R::Decode(grid, corrupted, sample, converted, stats) == S::InvalidTriangle);
    corrupt.back() = oracle[7];
    corrupt.back().b[3] = 0;
    CHECK(R::Decode(grid, corrupted, sample, converted, stats) == S::InvalidTriangle);
    corrupt.back() = oracle[7];
    corrupt.back().c = corrupt.back().b;
    CHECK(R::Decode(grid, corrupted, sample, converted, stats) == S::InvalidTriangle);
    corrupt.back() = {{0.5f,0,0,1},{0.5f,0.5f,0.5f,1},{0.5f,1,1,1}};
    CHECK(R::Decode(grid, corrupted, sample, converted, stats) == S::InvalidTriangle);
    CHECK(preserved());

    const R::Limits limited{8, baseline.peakBytes + held - 1};
    CHECK(R::Decode(grid, captured, sample, converted, stats, limited) == S::LimitExceeded && preserved());
    CHECK(R::Decode(grid, captured, sample, converted, stats, {7, 32u*1024u*1024u}) == S::LimitExceeded && preserved());
    CHECK(R::Decode(grid, captured, sample, converted, stats, {8, baseline.peakBytes + held}) == S::Ok);
    CHECK(stats.previousMeshBytes == held && stats.peakBytes == baseline.peakBytes + held);
    const auto peakWithReplacement = stats.peakBytes;
    CHECK(R::Decode(grid, {nullptr, 0, 48, 0}, sample, converted, stats) == S::Empty);
    CHECK(converted.indices.empty() && converted.vertices.empty() && stats.readbackBytes == 0 &&
          stats.decodedMeshBytes == 0 && stats.normalScratchBytes == 0);

    // CPU-derived curved fixture: ensures the analytic normal path is
    // not accidentally replaced by a constant or by face-normal shading.
    const F::Grid curvedGrid{{0,0,0}, {2,2,2}, 2, 2, 2};
    const auto sphere = [](F::Vec3 p) { return std::hypot(p.x - 1, p.y - 1, p.z - 1) - 0.75; };
    F::Mesh curvedReference;
    CHECK(F::Extract(curvedGrid, sphere, curvedReference) == F::Status::Ok && !curvedReference.indices.empty());
    const auto packPoint = [&](std::size_t index)
    {
        const auto& p = curvedReference.vertices[curvedReference.indices[index]].position;
        return std::array<float,4>{float(p.x),float(p.y),float(p.z),1.0f};
    };
    std::vector<B::TriangleRecord> curvedRecords;
    for (std::size_t i = 0; i < curvedReference.indices.size(); i += 3)
        curvedRecords.push_back({packPoint(i), packPoint(i + 1), packPoint(i + 2)});
    CHECK(R::Decode(curvedGrid,
                    {curvedRecords.data(), curvedRecords.size()*sizeof(B::TriangleRecord), 48,
                     static_cast<std::uint32_t>(curvedRecords.size())},
                    sphere, converted, stats) == S::Ok);
    CHECK(converted.indices.size() == curvedReference.indices.size());
    for (const auto& vertex : converted.vertices)
    {
        const auto p = vertex.position;
        const auto n = vertex.normal;
        const double length = std::hypot(p.x - 1, p.y - 1, p.z - 1);
        CHECK((n.x*(p.x-1)+n.y*(p.y-1)+n.z*(p.z-1))/length > 0.99999);
    }

    std::printf("field_mesh_readback: %u checks passed; %zu Vulkan-oracle faces, logical CPU peak %llu / %llu bytes (initial / replacement)\n",
                checks, std::size(oracle), static_cast<unsigned long long>(baseline.peakBytes),
                static_cast<unsigned long long>(peakWithReplacement));
}
