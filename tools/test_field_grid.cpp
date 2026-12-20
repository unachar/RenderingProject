#include "rendering/field/fieldgrid.h"
#include "science/core/scientificfield.h"
#include "science/gpu/sparsefield.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

namespace F = UnifiedField;
namespace G = F::FieldGrid;
static unsigned checks;
static void Check(bool condition, int line)
{
    ++checks;
    if (!condition)
    {
        std::fprintf(stderr, "field_grid: failure at line %d\n", line);
        std::exit(EXIT_FAILURE);
    }
}
#define CHECK(condition) Check((condition), __LINE__)

static void TestVectorGrid()
{
    using K = F::FieldKind;
    using B = G::Boundary;
    const G::Domain cube({{}, {1, 1, 1}, {2, 2, 2}});
    const F::Vec3 query{0.25, 0.5, 0.75};
    unsigned reads = 0;
    const auto flow = [&](std::size_t x, std::size_t y, std::size_t z)
    {
        ++reads;
        CHECK(x < 2 && y < 2 && z < 2);
        return F::VectorSample::VelocityMetresPerSecond({
            2.0 * x + 4.0 * y + 8.0 * z, -double(x) + 2.0 * y, 3.0 * z - 4.0 * x});
    };
    const auto in = cube.LinearVector(query, K::Velocity, B::Reject, flow);
    CHECK(in.IsValid() && in.kind == K::Velocity && reads == 8);
    CHECK(in.value.x == 8.5 && in.value.y == 0.75 && in.value.z == 1.25);
    CHECK(!cube.LinearVector(query, K::Density, B::Reject, flow).IsValid() && reads == 8);
    const auto zero = cube.LinearVector({4, 0, 0}, K::Vector, B::Zero, flow);
    CHECK(zero.IsValid() && zero.kind == K::Vector && reads == 8);
    CHECK(zero.value.x == 0 && zero.value.y == 0 && zero.value.z == 0);
    const auto zeroVelocity = cube.LinearVector({4, 0, 0}, K::Velocity, B::Zero, flow);
    CHECK(zeroVelocity.IsValid() && zeroVelocity.kind == K::Velocity && reads == 8);
    CHECK(!cube.LinearVector({4, 0, 0}, K::Velocity, B::Reject, flow).IsValid() && reads == 8);
    const auto clamp = cube.LinearVector({4, 0, 0}, K::Velocity, B::Clamp, flow);
    CHECK(clamp.IsValid() && clamp.value.x == 2 && clamp.value.y == -1 && clamp.value.z == -4 && reads == 9);
    CHECK(!cube.LinearVector(query, K::Vector, B::Reject, flow).IsValid());

    unsigned cornerReads = 0;
    const auto mixed = [&](std::size_t x, std::size_t y, std::size_t z)
    {
        ++cornerReads;
        return x == 0 && y == 0 && z == 0 ? F::VectorSample::Vector({-1, 2, 3}) :
            F::VectorSample::VelocityMetresPerSecond({1, 2, 3});
    };
    CHECK(cube.LinearVector({}, K::Vector, B::Reject, mixed).value.x == -1 && cornerReads == 1);
    CHECK(!cube.LinearVector({0.125, 0, 0}, K::Vector, B::Reject, mixed).IsValid());

    const double nan = std::numeric_limits<double>::quiet_NaN();
    const F::Vec3 vectors[]{{1, 2, 3}, {5, -2, 7}, {9, 10, 11}, {13, 14, 15},
                           {17, 18, 19}, {21, 22, 23}, {25, 26, 27}, {29, 30, 31}};
    const G::DenseView<F::Vec3> packed(cube, vectors, 8);
    const auto sample = packed.LinearVector({0.25, 0, 0}, K::Vector, B::Reject);
    CHECK(sample.IsValid() && sample.kind == K::Vector);
    CHECK(sample.value.x == 2 && sample.value.y == 1 && sample.value.z == 4);
    CHECK(packed.LinearVector({1, 1, 1}, K::Velocity, B::Reject).value.z == 31);
    CHECK(!packed.Linear({}, K::Scalar, B::Reject).IsValid());
    CHECK(!packed.NearestMaterial({}, B::Reject).IsValid());
    const G::DenseView<F::Vec3> shortPacked(cube, vectors, 7);
    CHECK(!shortPacked.IsValid() && !shortPacked.LinearVector({}, K::Velocity, B::Zero).IsValid());
    const G::Domain line({{}, {1, 1, 1}, {2, 1, 1}});
    const F::Vec3 bad[]{{1, 2, 3}, {8, nan, 9}};
    const G::DenseView<F::Vec3> packedBad(line, bad, 2);
    CHECK(packedBad.LinearVector({}, K::Velocity, B::Reject).IsValid());
    CHECK(!packedBad.LinearVector({0.5, 0, 0}, K::Velocity, B::Reject).IsValid());
    const double plain[]{1, 2};
    CHECK(!G::DenseView<double>(line, plain, 2).LinearVector({}, K::Vector, B::Reject).IsValid());
}

static void TestStaggeredVelocity()
{
    using B = G::Boundary;
    using K = F::FieldKind;
    Science::ScientificField u("u", "m/s", 3, 2, 2, 0, 0.5f, 0.5f);
    Science::ScientificField v("v", "m/s", 2, 3, 2, 0.5f, 0, 0.5f);
    Science::ScientificField w("w", "m/s", 2, 2, 3, 0.5f, 0.5f, 0);
    for (int z = 0; z < 2; ++z)
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 3; ++x)
                u.At(x, y, z) = 2.0f * x + (y + 0.5f) - (z + 0.5f);
    for (int z = 0; z < 2; ++z)
        for (int y = 0; y < 3; ++y)
            for (int x = 0; x < 2; ++x)
                v.At(x, y, z) = -(x + 0.5f) + 3.0f * y + (z + 0.5f);
    for (int z = 0; z < 3; ++z)
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 2; ++x)
                w.At(x, y, z) = (x + 0.5f) - 2.0f * (y + 0.5f) + 4.0f * z;

    const auto view = [](const Science::ScientificField& f, F::Vec3 origin)
    {
        const G::Layout layout{origin, {1, 1, 1},
            {std::size_t(f.SizeX()), std::size_t(f.SizeY()), std::size_t(f.SizeZ())}};
        return G::DenseView<float>(G::Domain(layout), f.Values().data(), f.Values().size());
    };
    const auto uView = view(u, {0, 0.5, 0.5}), vView = view(v, {0.5, 0, 0.5}), wView = view(w, {0.5, 0.5, 0});
    const G::StaggeredVelocityView<float> staggered(uView, vView, wView);
    CHECK(staggered.IsValid());
    const auto inside = staggered.SampleAt({0.75, 1.25, 0.75}, B::Reject);
    CHECK(inside.IsValid() && inside.kind == K::Velocity);
    CHECK(inside.value.x == 2 && inside.value.y == 3.75 && inside.value.z == 1.25);
    const F::Vec3 outsideSome{0.25, 0.75, 1.0};
    CHECK(!staggered.SampleAt(outsideSome, B::Reject).IsValid());
    const auto zero = staggered.SampleAt(outsideSome, B::Zero);
    CHECK(zero.IsValid() && zero.value.x == 0.25 && zero.value.y == 0 && zero.value.z == 0);
    const auto clamp = staggered.SampleAt(outsideSome, B::Clamp);
    CHECK(clamp.IsValid() && clamp.value.x == 0.25 && clamp.value.y == 2.75 && clamp.value.z == 3);
    CHECK(staggered.SampleAt({0.5, 1, 0.5}, B::Reject).IsValid());
    v.At(0, 1, 0) = std::numeric_limits<float>::quiet_NaN();
    CHECK(!staggered.SampleAt({0.5, 1, 0.5}, B::Reject).IsValid());

    const G::DenseView<float> invalid(G::Domain({{}, {1, 1, 1}, {2, 2, 2}}), nullptr, 8);
    const G::StaggeredVelocityView<float> broken(uView, invalid, wView);
    CHECK(!broken.IsValid() && !broken.SampleAt(outsideSome, B::Zero).IsValid());
}

int main()
{
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto inf = std::numeric_limits<double>::infinity();
    const auto maximum = (std::numeric_limits<double>::max)();
    const auto maxSize = (std::numeric_limits<std::size_t>::max)();
    const auto maxId = (std::numeric_limits<std::uint32_t>::max)();
    using K = F::FieldKind;
    using B = G::Boundary;

    // Borrow the actual ScientificField storage but not its X/Z wrapping or
    // voxel-unit positioning. Index 0,0,0 is at the supplied metre coordinate.
    Science::ScientificField data("temperature", "K", 3, 2, 2, 0.5f, 0.5f, 0.5f);
    for (int z = 0; z < 2; ++z)
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 3; ++x)
                data.At(x, y, z) = 250.0f + x + 10.0f * y + 100.0f * z;
    const auto original = data.Values();
    const F::Vec3 origin{1e12, -1e12, 5};
    const G::Layout layout{origin, {0.25, 2, 4}, {3, 2, 2}};
    const G::Domain domain(layout);
    const G::DenseView<float> view(domain, data.Values().data(), data.Values().size());
    CHECK(domain.IsValid() && domain.Size() == 12 && view.IsValid());
    const auto inner = view.Linear({origin.x + 0.125, origin.y + 0.5, 6}, K::Temperature, B::Reject);
    CHECK(inner.IsValid() && inner.kind == K::Temperature && inner.value == 278);
    CHECK(view.Linear(origin, K::Temperature, B::Reject).value == 250);
    CHECK(view.Linear({origin.x + 0.5, origin.y + 2, 9}, K::Temperature, B::Reject).value == 362);
    const F::Vec3 outside{origin.x - 0.25, origin.y + 2, 9};
    CHECK(!view.Linear(outside, K::Temperature, B::Reject).IsValid());
    CHECK(view.Linear(outside, K::Temperature, B::Zero).value == 0.0);
    CHECK(view.Linear(outside, K::Temperature, B::Clamp).value == 360);
    CHECK(view.Linear({-maximum, origin.y + 2, 9}, K::Temperature, B::Clamp).value == 360);
    CHECK(!view.Linear({nan, origin.y, 5}, K::Temperature, B::Zero).IsValid());
    CHECK(!view.Linear({inf, origin.y, 5}, K::Temperature, B::Clamp).IsValid());
    CHECK(!view.Linear(origin, K::SignedSurface, B::Reject).IsValid());
    CHECK(!view.Linear(origin, K::Material, B::Reject).IsValid());
    CHECK(!view.Linear(origin, K::Velocity, B::Reject).IsValid());
    CHECK(!view.Linear(origin, K::Temperature, static_cast<B>(123)).IsValid());
    CHECK(data.Values() == original);

    // Exact unweighted neighbors are never touched, even for a decimal spacing
    // at a large coordinate. A weighted missing/invalid neighbor is rejected.
    const G::Domain line({{1e12, 4, 7}, {0.1, 1, 1}, {3, 1, 1}});
    CHECK(line.IsValid());
    const double values[]{3.0, 5.0, nan};
    const G::DenseView<double> dline(line, values, 3);
    const double grid1 = std::fma(0.1, 1.0, 1e12);
    const double grid2 = std::fma(0.1, 2.0, 1e12);
    CHECK(dline.Linear({grid1, 4, 7}, K::Density, B::Reject).value == 5);
    CHECK(!dline.Linear({grid2, 4, 7}, K::Density, B::Reject).IsValid());
    CHECK(!dline.Linear({grid1 + 0.06, 4, 7}, K::Density, B::Reject).IsValid());
    CHECK(!dline.Linear({grid1, 3.9, 7}, K::Density, B::Reject).IsValid());
    CHECK(dline.Linear({grid1, 3.9, 7}, K::Density, B::Zero).value == 0);
    CHECK(dline.Linear({grid1, 3.9, 7}, K::Density, B::Clamp).value == 5);

    // Shared face exactness: both XYZ views own a copy of each lattice value on
    // x=1, while other corners are independently sampled.
    const double lhs[]{2, 8, 3, 10, 4, 12, 5, 14};
    const double rhs[]{8, 18, 10, 20, 12, 22, 14, 24};
    const G::DenseView<double> left(G::Domain({{0, 0, 0}, {1, 1, 1}, {2, 2, 2}}), lhs, 8);
    const G::DenseView<double> right(G::Domain({{1, 0, 0}, {1, 1, 1}, {2, 2, 2}}), rhs, 8);
    const auto a = left.Linear({1, 0.25, 0.5}, K::Extinction, B::Reject);
    const auto b = right.Linear({1, 0.25, 0.5}, K::Extinction, B::Reject);
    CHECK(a.IsValid() && b.IsValid() && a.value == 10.5 && b.value == a.value);

    const double opposite[]{maximum, -maximum};
    const G::Domain unitLine({{}, {1, 1, 1}, {2, 1, 1}});
    const G::DenseView<double> big(unitLine, opposite, 2);
    CHECK(big.Linear({0.5, 0, 0}, K::Scalar, B::Reject).value == 0.0);
    CHECK(!big.Linear({0.5, 0, 0}, K::Density, B::Reject).IsValid());
    const double moisture[]{0.5, 1.5};
    const G::DenseView<double> humid(unitLine, moisture, 2);
    CHECK(humid.Linear({}, K::Moisture, B::Reject).value == 0.5);
    CHECK(!humid.Linear({0.25, 0, 0}, K::Moisture, B::Reject).IsValid());

    const std::uint32_t ids[]{11, maxId};
    const G::DenseView<std::uint32_t> materials(unitLine, ids, 2);
    CHECK(materials.NearestMaterial({0.499, 0, 0}, B::Reject).material == 11);
    CHECK(materials.NearestMaterial({0.5, 0, 0}, B::Reject).material == maxId);
    CHECK(materials.NearestMaterial({0.95, 0, 0}, B::Reject).kind == K::Material);
    CHECK(materials.NearestMaterial({1.001, 0, 0}, B::Clamp).material == maxId);
    CHECK(!materials.NearestMaterial({1.001, 0, 0}, B::Reject).IsValid());
    CHECK(materials.NearestMaterial({1.001, 0, 0}, B::Zero).IsValid());
    CHECK(materials.NearestMaterial({1.001, 0, 0}, B::Zero).material == 0);
    CHECK(!materials.Linear({}, K::Scalar, B::Reject).IsValid());
    CHECK(!big.NearestMaterial({}, B::Reject).IsValid());

    // Callback locality uses the existing brick field without causing allocation.
    // Its declared background is meaningful; a different provider may report
    // absent data as an invalid Sample instead.
    Science::SparseField sparse(17, 2, 2, 0.0f);
    sparse.Set(8, 0, 0, 2.0f);
    const G::Domain bricks({{}, {1, 1, 1}, {17, 2, 2}});
    unsigned fetches = 0;
    const auto lookup = [&](std::size_t x, std::size_t y, std::size_t z)
    {
        ++fetches;
        CHECK(x < 17 && y < 2 && z < 2);
        return F::Sample::Density(sparse.Get(int(x), int(y), int(z)));
    };
    CHECK(bricks.Linear({7.5, 0, 0}, K::Density, B::Reject, lookup).value == 1.0);
    CHECK(fetches == 2 && sparse.AllocatedBricks() == 1);
    CHECK(bricks.Linear({7.5, 0.5, 0.5}, K::Density, B::Reject, lookup).value == 0.25);
    CHECK(fetches == 10 && sparse.AllocatedBricks() == 1);
    CHECK(bricks.Linear({-1, 0.5, 0.5}, K::Density, B::Zero, lookup).value == 0.0 && fetches == 10);
    const auto missing = [](std::size_t x, std::size_t, std::size_t)
    {
        return x == 8 ? F::Sample::Density(2.0) : F::Sample{};
    };
    CHECK(!bricks.Linear({7.5, 0, 0}, K::Density, B::Reject, missing).IsValid());
    CHECK(bricks.Linear({8, 0, 0}, K::Density, B::Reject, missing).value == 2.0);
    CHECK(!bricks.Linear({8, 0, 0}, K::Pressure, B::Reject, lookup).IsValid());

    // Malformed layouts or storage must not cause pointer offset/size overflow.
    CHECK(!G::Domain({{}, {1, 1, 1}, {0, 1, 1}}).IsValid());
    CHECK(!G::Domain({{}, {1, 1, 1}, {maxSize, 2, 2}}).IsValid());
    CHECK(!G::Domain({{}, {1, 1, 1}, {1u << 24, 1u << 24, 1u << 24}}).IsValid());
    CHECK(!G::Domain({{}, {0, 1, 1}, {2, 1, 1}}).IsValid());
    CHECK(!G::Domain({{}, {inf, 1, 1}, {2, 1, 1}}).IsValid());
    CHECK(!G::Domain({{nan, 0, 0}, {1, 1, 1}, {2, 1, 1}}).IsValid());
    CHECK(!G::Domain({{}, {maximum, 1, 1}, {3, 1, 1}}).IsValid());
    CHECK(!G::Domain({{1e18, 0, 0}, {1, 1, 1}, {2, 1, 1}}).IsValid());
    // At a binade transition, step == the largest ULP can still give
    // adjacent ties that round to the same even sample position.
    const double oneUlp = std::ldexp(1.0, -52);
    const double beforeOne = std::nextafter(1.0, 0.0);
    CHECK(std::fma(oneUlp, 2.0, beforeOne) == std::fma(oneUlp, 3.0, beforeOne));
    CHECK(!G::Domain({{beforeOne, 0, 0}, {oneUlp, 1, 1}, {5, 1, 1}}).IsValid());
    const G::Domain tooManyBytes({{}, {1, 1, 1}, {1u << 30, 1u << 30, 1}});
    const G::DenseView<double> impossible(tooManyBytes, opposite, maxSize);
    CHECK(!impossible.IsValid());

    const G::Domain tinyWeight({{}, {1e300, 1, 1}, {2, 1, 1}});
    const double badFarCorner[]{1.0, nan};
    const G::DenseView<double> tinyWeightView(tinyWeight, badFarCorner, 2);
    CHECK(tinyWeightView.Linear({}, K::Density, B::Reject).value == 1.0);
    CHECK(!tinyWeightView.Linear({std::numeric_limits<double>::denorm_min(), 0, 0}, K::Density, B::Reject).IsValid());

    const G::DenseView<double> shortView(unitLine, opposite, 1);
    const G::DenseView<double> nullView(unitLine, nullptr, 2);
    CHECK(!shortView.IsValid() && !shortView.Linear({}, K::Scalar, B::Zero).IsValid());
    CHECK(!nullView.IsValid() && !nullView.Linear({}, K::Scalar, B::Clamp).IsValid());
    TestVectorGrid();
    TestStaggeredVelocity();
    std::printf("field_grid: %u checks passed\n", checks);
}
