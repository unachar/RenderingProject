// g++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -Isource tools/test_field_mesh_readback_indexed.cpp -o /tmp/field-indexed
#include "rendering/field/fieldmeshreadback.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace R = UnifiedField::FieldMeshReadback;
namespace B = UnifiedField::FieldMeshBudget;
namespace F = FieldSurface;
using S = R::Status;
using Face = B::TriangleRecord;
static unsigned checks = 0;
static void Check(bool pass, int line, const char* expression)
{
    ++checks;
    if (!pass) { std::fprintf(stderr, "indexed readback line %d: %s\n", line, expression); std::exit(1); }
}
#define CHECK(...) Check(bool((__VA_ARGS__)), __LINE__, #__VA_ARGS__)
static bool Bits(F::Vec3 a, F::Vec3 b)
{
    return std::memcmp(&a.x,&b.x,sizeof(double)) == 0 && std::memcmp(&a.y,&b.y,sizeof(double)) == 0 &&
        std::memcmp(&a.z,&b.z,sizeof(double)) == 0;
}
static R::PackedView Packed(const std::vector<Face>& raw)
{
    return {raw.data(),raw.size()*sizeof(Face),sizeof(Face),static_cast<std::uint32_t>(raw.size())};
}

template<class Evaluate>
static void Compare(F::Grid grid, const std::vector<Face>& raw, const Evaluate& evaluate,
                    std::size_t unique, std::size_t singular, std::size_t vertices)
{
    F::Mesh old, indexed, repeat;
    R::Statistics oldStats;
    R::IndexedStatistics newStats, repeatStats;
    unsigned oldProbes = 0, newProbes = 0;
    CHECK(R::Decode(grid, Packed(raw), [&](F::Vec3 p) {++oldProbes; return evaluate(p);}, old, oldStats) == S::Ok);
    CHECK(R::DecodeIndexed(grid, Packed(raw), [&](F::Vec3 p) {++newProbes; return evaluate(p);},
                           indexed, newStats) == S::Ok);
    CHECK(old.indices.size() == indexed.indices.size());
    CHECK(newStats.uniquePositions == unique && newStats.singularPositions == singular);
    CHECK(indexed.vertices.size() == vertices);
    CHECK(oldProbes == raw.size()*18 && newProbes == unique*6);
    CHECK(newStats.gradientProbes == newProbes && newStats.inputCorners == 3*raw.size());
    for (unsigned i = 0; i < old.indices.size(); ++i)
    {
        const auto& a = old.vertices[old.indices[i]];
        const auto& b = indexed.vertices[indexed.indices[i]];
        CHECK(Bits(a.position,b.position) && Bits(a.normal,b.normal));
    }
    CHECK(newStats.bytes.normalScratchBytes >= newStats.inputCorners * 16u);
    CHECK(newStats.bytes.decodedMeshBytes == indexed.vertices.capacity()*sizeof(F::Vertex) +
          indexed.indices.capacity()*sizeof(std::uint32_t));
    CHECK(R::DecodeIndexed(grid,Packed(raw),evaluate,repeat,repeatStats) == S::Ok);
    CHECK(indexed.indices == repeat.indices && indexed.vertices.size() == repeat.vertices.size());
    for (unsigned i=0;i<indexed.vertices.size();++i)
    {
        CHECK(Bits(indexed.vertices[i].position,repeat.vertices[i].position));
        CHECK(Bits(indexed.vertices[i].normal,repeat.vertices[i].normal));
    }
}

int main()
{
    const auto keys = R::Detail::MakeKey({-0.0f,0.0f,std::numeric_limits<float>::denorm_min(),1.0f},23);
    CHECK(keys.coordinate == std::array<std::uint32_t,3>{0,0,1} && keys.corner == 23);
    const F::Grid grid{{-4,-2,-3},{4,4,3},1,1,1};
    const auto plane = [](F::Vec3 p) { return p.x; };
    const std::vector<Face> raw{
        {{0.5,0,0,1},{0.5,0.5,0,1},{0.5,0.5,0.5,1}},
        {{0.5,-0.0f,0,1},{0.5,0.5,0.5,1},{0.5,0,0.5,1}},
        {{0.5,0.5,0,1},{0.5,1,0,1},{0.5,1,0.5,1}},
        {{0.5,0.5,0,1},{0.5,1,0.5,1},{0.5,0.5,0.5,1}},
        {{0.5,0,0.5,1},{0.5,0.5,0.5,1},{0.5,0.5,1,1}},
        {{0.5,0,0.5,1},{0.5,0.5,1,1},{0.5,0,1,1}},
        {{0.5,0.5,0.5,1},{0.5,1,0.5,1},{0.5,1,1,1}},
        {{0.5,0.5,0.5,1},{0.5,1,1,1},{0.5,0.5,1,1}}};
    Compare(grid, raw, plane, 9,0,9);
    Compare(grid, raw, [](F::Vec3 p) { return -2*p.x-3*p.y-4*p.z; },9,0,9);
    const std::vector<Face> opposing{raw[0], {raw[0].a, raw[0].c, raw[0].b}};
    Compare(grid, opposing, [](F::Vec3 p) { return -std::abs(p.x); },3,3,6);
    Compare(grid, opposing, [](F::Vec3 p) { return p.y == -2.0 ? -std::abs(p.x) : p.x; },3,1,4);
    auto near = opposing;
    for (auto* p : {&near[1].a,&near[1].b,&near[1].c}) (*p)[0] = std::nextafter((*p)[0], 1.0f);
    Compare(grid, near, plane,6,0,6);

    R::IndexedStatistics stats;
    F::Mesh out{};
    CHECK(R::DecodeIndexed(grid,Packed(raw),plane,out,stats) == S::Ok);
    const auto oldStats = stats;
    const auto oldIndex = out.indices;
    const auto held = out.vertices.capacity()*sizeof(F::Vertex) + out.indices.capacity()*sizeof(std::uint32_t);
    auto corrupt = raw;
    corrupt.back().b[3] = 0;
    CHECK(R::DecodeIndexed(grid,Packed(corrupt),plane,out,stats) == S::InvalidTriangle);
    CHECK(out.indices == oldIndex && stats.bytes.peakBytes == oldStats.bytes.peakBytes);
    corrupt.back() = raw.back();
    corrupt.back().a = corrupt.back().b;
    CHECK(R::DecodeIndexed(grid,Packed(corrupt),plane,out,stats) == S::InvalidTriangle);
    CHECK(out.indices == oldIndex && stats.gradientProbes == oldStats.gradientProbes);
    CHECK(R::DecodeIndexed(grid,Packed(raw),[](F::Vec3) { return NAN; },out,stats) == S::InvalidSample);
    CHECK(out.indices == oldIndex);
    CHECK(R::DecodeIndexed(grid,Packed(raw),plane,out,stats,{8,oldStats.bytes.peakBytes+held-1}) == S::LimitExceeded);
    CHECK(out.indices == oldIndex && stats.bytes.peakBytes == oldStats.bytes.peakBytes);
    CHECK(R::DecodeIndexed(grid,Packed(raw),plane,out,stats,{8,oldStats.bytes.peakBytes+held}) == S::Ok);
    CHECK(R::DecodeIndexed(grid,{},plane,out,stats) == S::Empty);
    CHECK(out.indices.empty() && stats.gradientProbes == 0 && stats.bytes.previousMeshBytes == held);
    std::printf("Field mesh indexed readback: %u checks; plane 24 -> 9 vertices, 144 -> 54 probes\n", checks);
}
