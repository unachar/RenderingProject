// Portable production-kernel test. From repository root:
// c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic tools/test_planet_transition.cpp -o /tmp/test_planet_transition
#include "../source/rendering/field/planettransition.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <set>
#include <vector>

namespace P = UnifiedField::PlanetTransition;
using Point = std::array<std::int64_t, 3>;
using Face = std::array<Point, 3>;
using Edge = std::array<Point, 2>;
using IsoEdge = std::array<Edge, 2>;
using IsoTriangle = std::array<Edge, 3>;
using Tets = std::vector<P::Tetrahedron>;

static unsigned checks = 0;
static void Check(bool condition, int line)
{
    ++checks;
    if (!condition)
    {
        std::fprintf(stderr, "planet_transition: failed line %d\n", line);
        std::exit(EXIT_FAILURE);
    }
}
#define CHECK(x) Check((x), __LINE__)

static Point AsPoint(P::Index3 p) { return {p.x, p.y, p.z}; }
static P::Index3 AsIndex(Point p) { return {p[0], p[1], p[2]}; }
static Point Sub(Point a, Point b) { return {a[0]-b[0], a[1]-b[1], a[2]-b[2]}; }
static Point Cross(Point a, Point b)
{
    return {a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]};
}
static std::int64_t Dot(Point a, Point b) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; }

template<class T, std::size_t N>
static auto Key(std::array<T, N> a)
{
    std::sort(a.begin(), a.end());
    return a;
}

struct Incidence { unsigned count = 0; int orient = 0; };

static constexpr unsigned outward[4][3] = {{1,2,3}, {0,3,2}, {0,1,3}, {0,2,1}};
static constexpr unsigned cycle[3][2] = {{0,1}, {1,2}, {2,0}};

static Face Side(const P::Tetrahedron& t, unsigned f)
{
    return {AsPoint(t[outward[f][0]]), AsPoint(t[outward[f][1]]), AsPoint(t[outward[f][2]])};
}

static void Bake(Tets& result, P::Cell cell)
{
    std::array<P::Tetrahedron, P::MaxTetrahedra> temporary{};
    std::size_t count = 0;
    CHECK(P::Build(cell, temporary.data(), temporary.size(), count) == P::Status::Ok);
    CHECK(count >= 6 && count <= temporary.size());
    result.insert(result.end(), temporary.begin(), temporary.begin() + count);
}

static std::set<Face> BoundaryAt(const Tets& tets, unsigned axis, std::int64_t plane)
{
    std::set<Face> result;
    for (const auto& tet : tets)
        for (unsigned i = 0; i != 4; ++i)
        {
            const auto f = Side(tet, i);
            if (f[0][axis] == plane && f[1][axis] == plane && f[2][axis] == plane)
                CHECK(result.insert(Key(f)).second);
        }
    return result;
}

static void TestPlanarFaces()
{
    static_assert(P::RequiredSplitEdges(0x3f) == 0xfff);
    static_assert(P::FaceBit(3, 0) == 0 && P::EdgeBit(0, 2, 0) == 0);
    // Shared phase is deliberately not a multiple of the coarse step.
    const Point lo{39, -57, 13};
    for (unsigned axis = 0; axis != 3; ++axis)
        for (unsigned side = 0; side != 2; ++side)
        {
            const auto face = P::FaceBit(axis, side);
            const auto split = P::RequiredSplitEdges(face);
            const unsigned u = (axis + 1) % 3, v = (axis + 2) % 3;
            const std::int64_t plane = lo[axis] + 4 * side;
            Tets coarse, fine;
            Bake(coarse, {AsIndex(lo), AsIndex(lo), 2, face, split});
            CHECK(coarse.size() == 22);
            std::set<Face> expected;
            for (std::int64_t j = 0; j < 4; j += 2)
                for (std::int64_t k = 0; k < 4; k += 2)
                {
                    Point neighbor = lo;
                    neighbor[axis] = plane - (side == 0 ? 2 : 0);
                    neighbor[u] += j;
                    neighbor[v] += k;
                    Bake(fine, {AsIndex(neighbor), AsIndex(lo), 1});
                    neighbor[axis] = plane;
                    auto upperU = neighbor, upperV = neighbor, opposite = neighbor;
                    upperU[u] += 2;
                    upperV[v] += 2;
                    opposite[u] += 2;
                    opposite[v] += 2;
                    expected.insert(Key(Face{neighbor, upperU, opposite}));
                    expected.insert(Key(Face{neighbor, opposite, upperV}));
                }
            CHECK(expected.size() == 8);
            CHECK(BoundaryAt(coarse, axis, plane) == expected);
            CHECK(BoundaryAt(fine, axis, plane) == expected);
        }
}

static Edge CellEdge(Point cell, unsigned axis, unsigned u, unsigned v)
{
    Point a = {2*cell[0], 2*cell[1], 2*cell[2]};
    a[(axis + 1) % 3] += 2 * u;
    a[(axis + 2) % 3] += 2 * v;
    auto b = a;
    b[axis] += 2;
    return {a, b};
}

static Tets Domain(const std::set<Point>& refined, bool propagate)
{
    // Derive global cube-edge incidence independently of the production cell.
    std::set<Edge> decisions;
    for (const auto& p : refined)
        for (unsigned axis = 0; axis != 3; ++axis)
            for (unsigned u = 0; u != 2; ++u)
                for (unsigned v = 0; v != 2; ++v)
                    decisions.insert(CellEdge(p, axis, u, v));

    Tets out;
    for (std::int64_t x = 0; x != 3; ++x)
        for (std::int64_t y = 0; y != 3; ++y)
            for (std::int64_t z = 0; z != 3; ++z)
            {
                const Point cell{x, y, z};
                const P::Index3 origin{2*x, 2*y, 2*z};
                if (refined.count(cell))
                {
                    for (std::int64_t i = 0; i != 2; ++i)
                        for (std::int64_t j = 0; j != 2; ++j)
                            for (std::int64_t k = 0; k != 2; ++k)
                                Bake(out, {{origin.x+i, origin.y+j, origin.z+k}, {}, 0});
                    continue;
                }
                std::uint8_t faces = 0;
                std::uint16_t edges = 0;
                for (unsigned axis = 0; axis != 3; ++axis)
                {
                    for (unsigned side = 0; side != 2; ++side)
                    {
                        auto near = cell;
                        near[axis] += side ? 1 : -1;
                        if (refined.count(near))
                            faces |= P::FaceBit(axis, side);
                    }
                    for (unsigned u = 0; u != 2; ++u)
                        for (unsigned v = 0; v != 2; ++v)
                            if (decisions.count(CellEdge(cell, axis, u, v)))
                                edges |= P::EdgeBit(axis, u, v);
                }
                // Valid individual cells but the missing edge-only propagation
                // makes the collection nonconforming. Negative control.
                if (!propagate)
                    edges = P::RequiredSplitEdges(faces);
                Bake(out, {origin, {}, 1, faces, edges});
            }
    return out;
}

static unsigned CheckTetrahedralBoundary(const Tets& tets)
{
    std::map<Face, Incidence> incidences;
    std::int64_t volume6 = 0;
    for (const auto& t : tets)
    {
        const auto a = AsPoint(t[0]), b = AsPoint(t[1]), c = AsPoint(t[2]), d = AsPoint(t[3]);
        const auto volume = Dot(Sub(b,a), Cross(Sub(c,a), Sub(d,a)));
        CHECK(volume > 0);
        volume6 += volume;
        for (unsigned side = 0; side != 4; ++side)
        {
            const auto f = Side(t, side);
            const unsigned inversions = (f[0] > f[1]) + (f[0] > f[2]) + (f[1] > f[2]);
            auto& occurrence = incidences[Key(f)];
            ++occurrence.count;
            occurrence.orient += inversions & 1u ? -1 : 1;
        }
    }
    CHECK(volume6 == 6 * 6 * 6 * 6);
    unsigned errors = 0;
    for (const auto& [f, incident] : incidences)
    {
        bool outer = false;
        for (unsigned axis = 0; axis != 3; ++axis)
            for (auto plane : {0, 6})
                outer |= f[0][axis] == plane && f[1][axis] == plane && f[2][axis] == plane;
        errors += outer ? incident.count != 1 : incident.count != 2 || incident.orient != 0;
    }
    return errors;
}

struct Root { Edge key; Point numerator; std::int64_t denominator; };
static Root Crossing(Point a, Point b, std::int64_t fa, std::int64_t fb)
{
    if (fb == 0)
        return {{b, b}, b, 1};
    return {Key(Edge{a,b}), {a[0]*fb-b[0]*fa, a[1]*fb-b[1]*fa, a[2]*fb-b[2]*fa}, fb-fa};
}
static Point Delta(const Root& a, const Root& b)
{
    return {a.numerator[0]*b.denominator-b.numerator[0]*a.denominator,
            a.numerator[1]*b.denominator-b.numerator[1]*a.denominator,
            a.numerator[2]*b.denominator-b.numerator[2]*a.denominator};
}

template<class Field>
static unsigned CheckWinding(const Tets& tets, Field field)
{
    std::map<IsoEdge, Incidence> incidences;
    std::set<IsoTriangle> unique;
    for (const auto& t : tets)
    {
        std::array<Point, 4> v{};
        std::array<std::int64_t, 4> samples{};
        std::array<unsigned, 4> solid{}, air{};
        unsigned n = 0, m = 0;
        for (unsigned i = 0; i != 4; ++i)
        {
            v[i] = AsPoint(t[i]);
            samples[i] = field(v[i]);
            (samples[i] < 0 ? solid[n++] : air[m++]) = i;
        }
        if (!n || !m)
            continue;
        const auto r = [&](unsigned s, unsigned a) { return Crossing(v[s], v[a], samples[s], samples[a]); };
        const auto outwardDirection = Sub(v[air[0]], v[solid[0]]);
        const auto emit = [&](Root a, Root b, Root c) {
            const auto sign = Dot(Cross(Delta(b,a), Delta(c,a)), outwardDirection);
            if (sign == 0 || a.key == b.key || b.key == c.key || c.key == a.key)
                return;
            if (sign < 0)
                std::swap(b, c);
            const IsoTriangle oriented{a.key, b.key, c.key};
            CHECK(unique.insert(Key(oriented)).second);
            for (const auto& pair : cycle)
            {
                const auto& first = oriented[pair[0]];
                const auto& second = oriented[pair[1]];
                auto& edge = incidences[Key(IsoEdge{first, second})];
                ++edge.count;
                edge.orient += first < second ? 1 : -1;
            }
        };
        if (n == 2)
        {
            const auto a = r(solid[0],air[0]), b = r(solid[0],air[1]);
            const auto c = r(solid[1],air[1]), d = r(solid[1],air[0]);
            emit(a,b,c);
            emit(a,c,d);
        }
        else if (n == 1)
            emit(r(solid[0],air[0]), r(solid[0],air[1]), r(solid[0],air[2]));
        else
            emit(r(solid[0],air[0]), r(solid[1],air[0]), r(solid[2],air[0]));
    }
    CHECK(!unique.empty());
    unsigned errors = 0;
    for (const auto& edge : incidences)
        errors += edge.second.count != 2 || edge.second.orient != 0;
    return errors;
}

static void TestAllMixedFaces()
{
    const Point centerNeighbors[] = {{0,1,1},{2,1,1},{1,0,1},{1,2,1},{1,1,0},{1,1,2}};
    const auto sphere = [](Point p) {
        const Point t{10*p[0]-29, 10*p[1]-31, 10*p[2]-30};
        return 4 * (Dot(t,t) - 533) + 1;
    };
    const auto box = [](Point p) {
        const auto t = Sub(p,{3,3,3});
        return (std::max)({std::abs(t[0]), std::abs(t[1]), std::abs(t[2])}) - 2;
    };
    unsigned configurations = 0;
    for (unsigned mask = 0; mask != 64; ++mask)
    {
        std::set<Point> refined;
        for (unsigned i = 0; i != 6; ++i)
            if (mask & (1u << i))
                refined.insert(centerNeighbors[i]);
        const auto tets = Domain(refined, true);
        CHECK(CheckTetrahedralBoundary(tets) == 0);
        CHECK(CheckWinding(tets, sphere) == 0);
        CHECK(CheckWinding(tets, box) == 0); // Exact samples equal zero on complete flat faces.
        ++configurations;
    }
    const auto diagonal = Domain({{0,0,0}, {2,2,2}}, true);
    CHECK(CheckTetrahedralBoundary(diagonal) == 0);
    CHECK(CheckWinding(diagonal, sphere) == 0);
    CHECK(CheckWinding(diagonal, box) == 0);
    const auto wrong = Domain({centerNeighbors[1]}, false);
    const unsigned badFaces = CheckTetrahedralBoundary(wrong);
    const unsigned badEdges = CheckWinding(wrong, sphere);
    CHECK(badFaces > 0 && badEdges > 0);
    std::printf("planet_transition: %u balanced configurations, exact opposite iso-edge winding\n",
                configurations + 1);
    std::printf("planet_transition: no edge-only propagation exposed %u bad faces and %u bad iso edges\n",
                badFaces, badEdges);
}

static void TestLimits()
{
    std::array<P::Tetrahedron, P::MaxTetrahedra> storage{};
    std::size_t count = 99;
    storage[0][0].x = 12345;
    const auto invalid = [&](P::Cell c) {
        CHECK(P::Build(c, storage.data(), storage.size(), count) == P::Status::InvalidCell);
        CHECK(count == 0 && storage[0][0].x == 12345);
    };
    const auto maxI = UnifiedField::PlanetField::Lattice::MaxIndex;
    const auto huge = (std::numeric_limits<std::int64_t>::max)();
    const auto tiny = (std::numeric_limits<std::int64_t>::min)();
    invalid({{}, {}, 52});
    invalid({{}, {}, 1, 0x40, 0});
    invalid({{}, {}, 1, 0, 0x1000});
    invalid({{}, {}, 1, 1, 0});
    invalid({{}, {}, 0, 1, P::RequiredSplitEdges(1)});
    invalid({{}, {}, 0, 0, 1});
    invalid({{1,2,2}, {}, 1});
    invalid({{maxI,0,0}, {maxI,0,0}, 0});
    invalid({{huge,0,0}, {tiny,0,0}, 1});
    invalid({{tiny,0,0}, {huge,0,0}, 1});
    invalid({{}, {huge,0,0}, 1});
    const P::Cell all{{}, {}, 1, 0x3f, 0xfff};
    CHECK(P::Build(all, storage.data(), storage.size() - 1, count) == P::Status::BufferTooSmall);
    CHECK(count == 0 && storage[0][0].x == 12345);
    CHECK(P::Build(all, nullptr, storage.size(), count) == P::Status::BufferTooSmall && count == 0);
    CHECK(P::Build(all, storage.data(), storage.size(), count) == P::Status::Ok && count == 48);
    CHECK(P::Build({{}, {}, 1, 0, 1}, storage.data(), storage.size(), count) == P::Status::Ok && count == 14);
    CHECK(P::Build({{maxI-1,-maxI,-1}, {}, 0}, storage.data(), storage.size(), count) == P::Status::Ok && count == 6);
    const P::Cell giant{{-(std::int64_t{1} << 51),0,0}, {}, 51, 0x3f, 0xfff};
    CHECK(P::Build(giant, storage.data(), storage.size(), count) == P::Status::Ok && count == 48);
    Point low{0,0,0}, high{0,0,0};
    for (const auto& tet : storage)
        for (const auto& vertex : tet)
            for (unsigned axis = 0; axis != 3; ++axis)
            {
                const auto point = AsPoint(vertex);
                low[axis] = (std::min)(low[axis], point[axis]);
                high[axis] = (std::max)(high[axis], point[axis]);
            }
    CHECK((low == Point{-(std::int64_t{1} << 51), 0, 0}));
    CHECK((high == Point{0, std::int64_t{1} << 51, std::int64_t{1} << 51}));
}

static void TestAllValidMaskPairs()
{
    std::array<P::Tetrahedron, P::MaxTetrahedra> out{};
    unsigned combinations = 0;
    for (unsigned faces = 0; faces != 64; ++faces)
    {
        const auto faceMask = static_cast<std::uint8_t>(faces);
        const auto required = P::RequiredSplitEdges(faceMask);
        for (unsigned edges = 0; edges != 4096; ++edges)
        {
            if ((edges & required) != required)
                continue;
            const auto split = static_cast<std::uint16_t>(edges);
            std::size_t count = 0;
            CHECK(P::Build({{}, {}, 1, faceMask, split}, out.data(), out.size(), count) == P::Status::Ok);
            CHECK(count >= 6 && count <= out.size());
            std::int64_t volume6 = 0;
            for (std::size_t i = 0; i != count; ++i)
            {
                const auto& t = out[i];
                const auto a = AsPoint(t[0]);
                const auto v = Dot(Sub(AsPoint(t[1]), a),
                                   Cross(Sub(AsPoint(t[2]), a), Sub(AsPoint(t[3]), a)));
                CHECK(v > 0);
                volume6 += v;
            }
            CHECK(volume6 == 6 * 2 * 2 * 2);
            ++combinations;
        }
    }
    std::printf("planet_transition: %u valid mask combinations preserved cell volume\n", combinations);
}

int main()
{
    TestLimits();
    TestAllValidMaskPairs();
    TestPlanarFaces();
    TestAllMixedFaces();
    std::printf("planet_transition: %u checks passed\n", checks);
}
