#include "rendering/field/fieldbrickbounds.h"
#include "science/gpu/sparsefield.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace F = UnifiedField;
namespace B = F::FieldBrickBounds;
namespace G = F::FieldGrid;
using K = F::FieldKind;

static unsigned checks;
static void Check(bool condition, int line)
{
    ++checks;
    if (!condition)
    {
        std::fprintf(stderr, "field_brick_bounds: failure at line %d\n", line);
        std::exit(EXIT_FAILURE);
    }
}
#define CHECK(condition) Check((condition), __LINE__)

int main()
{
    // Each interior brick stores its terminal node. The right edge of the
    // final, partial brick is also a node, not an out-of-bounds cell.
    const G::Layout layout{{}, {1, 2, 0.5}, {6, 3, 3}};
    const G::Domain sampling(layout);
    B::Request full;
    full.cells = {{0, 0, 0}, {5, 2, 2}};
    full.brickCells = 2;
    full.sourceRevision = 42;
    unsigned reads = 0;
    const auto emission = [&](std::size_t x, std::size_t y, std::size_t z)
    {
        CHECK(x < 6 && y < 3 && z < 3);
        ++reads;
        const double v = x == 2 && y == 2 && z == 2 ? 8 : x == 5 && y == 0 && z == 0 ? 7 : 0;
        return F::Sample::EmissionCoefficient(v);
    };
    B::Directory directory;
    CHECK(!B::Bounds{}.IsExactlyZero()); // Default metadata has not certified an empty medium.
    CHECK(!directory.IsValid() && !directory.FindCell({0, 0, 0}));
    CHECK(B::Build(layout, K::Emission, full, emission, directory) == B::Status::Ok);
    CHECK(directory.IsValid() && directory.Kind() == K::Emission && directory.SourceRevision() == 42);
    CHECK(directory.GridLayout().spacing.y == 2 && directory.GridLayout().shape[0] == 6);
    CHECK((directory.BrickShape() == B::Index{3, 1, 1}));
    CHECK((directory.ClippedCells().end == B::Index{5, 2, 2}));
    CHECK(directory.Size() == 3 && reads == 72);
    const auto* left = directory.FindBrick({0, 0, 0});
    const auto* middle = directory.FindCell({2, 1, 1});
    const auto* last = directory.FindCell({4, 0, 1});
    CHECK(left && middle && last);
    CHECK(left->minimum == 0 && left->maximum == 8 && middle->maximum == 8 && last->maximum == 7);
    CHECK(directory.FindCell({1, 0, 0}) == left && directory.FindCell({3, 1, 1}) == middle);
    CHECK(!directory.FindCell({5, 1, 1}) && !directory.FindBrick({3, 0, 0}));
    const auto lastBox = directory.BrickCellsAt({2, 0, 0});
    CHECK((lastBox && lastBox->begin == B::Index{4, 0, 0} && lastBox->end == B::Index{5, 2, 2}));
    CHECK(!directory.BrickCellsAt({2, 1, 0}));
    CHECK(!directory.CertifiesZeroCell({0, 0, 0}, K::Emission, 42));
    for (std::size_t z = 0; z < 2; ++z)
        for (std::size_t y = 0; y < 2; ++y)
            for (std::size_t x = 0; x < 5; ++x)
            {
                const auto* bounds = directory.FindCell({x, y, z});
                const auto sample = sampling.Linear({x + 0.25, (y + 0.625) * 2, (z + 0.875) * 0.5},
                                                    K::Emission, G::Boundary::Reject, emission);
                CHECK(sample.IsValid() && bounds && sample.value >= bounds->minimum && sample.value <= bounds->maximum);
            }

    const auto atX4 = [](std::size_t x, std::size_t y, std::size_t z)
    {
        return F::Sample::EmissionCoefficient(x == 4 && y == 0 && z == 0 ? 3 : 0);
    };
    CHECK(B::Build(layout, K::Emission, full, atX4, directory) == B::Status::Ok);
    CHECK(directory.CertifiesZeroCell({1, 1, 1}, K::Emission, 42));
    CHECK(directory.FindCell({3, 1, 1})->maximum == 3 && directory.FindCell({4, 1, 1})->maximum == 3);

    B::Request clip{{{1, 1, 0}, {5, 2, 1}}, 3, {}, 55};
    unsigned clippedReads = 0;
    const auto clipped = [&](std::size_t x, std::size_t y, std::size_t z)
    {
        CHECK(x >= 1 && x <= 5 && y >= 1 && y <= 2 && z <= 1);
        ++clippedReads;
        return F::Sample::ExtinctionPerMetre(static_cast<double>(x + 10 * y));
    };
    CHECK(B::Build(layout, K::Extinction, clip, clipped, directory) == B::Status::Ok);
    CHECK((directory.BrickShape() == B::Index{2, 1, 1} && clippedReads == 24));
    CHECK(!directory.FindCell({0, 1, 0}) && !directory.FindCell({1, 0, 0}) && !directory.FindCell({1, 1, 1}));
    CHECK(directory.FindCell({1, 1, 0})->minimum == 11 && directory.FindCell({3, 1, 0})->maximum == 24);
    CHECK(directory.FindCell({4, 1, 0})->minimum == 14 && directory.FindCell({4, 1, 0})->maximum == 25);

    const G::Layout cube{{}, {1, 1, 1}, {3, 3, 3}};
    const B::Request one{{{}, {2, 2, 2}}, 2, {}, 88};
    const auto zeroEmission = [](std::size_t x, std::size_t, std::size_t)
    {
        return F::Sample::EmissionCoefficient(x & 1u ? -0.0 : 0.0);
    };
    CHECK(B::Build(cube, K::Emission, one, zeroEmission, directory) == B::Status::Ok);
    CHECK(directory.FindCell({1, 1, 1})->minimum == 0.0 && directory.FindCell({0, 0, 0})->maximum == 0.0);
    CHECK(directory.CertifiesZeroCell({0, 0, 0}, K::Emission, 88));
    CHECK(!directory.CertifiesZeroCell({0, 0, 0}, K::Extinction, 88));
    CHECK(!directory.CertifiesZeroCell({0, 0, 0}, K::Emission, 89));
    CHECK(!directory.CertifiesZeroCell({2, 0, 0}, K::Emission, 88));
    const auto negative = [](std::size_t x, std::size_t y, std::size_t z)
    {
        return F::Sample::Scalar(-1.0 - 10 * x - 2 * y - z);
    };
    B::Directory signedDirectory;
    CHECK(B::Build(cube, K::Scalar, one, negative, signedDirectory) == B::Status::Ok);
    CHECK(signedDirectory.FindCell({0, 0, 0})->minimum == -27 && signedDirectory.FindCell({0, 0, 0})->maximum == -1);
    CHECK(!signedDirectory.CertifiesZeroCell({0, 0, 0}, K::Scalar, 88));

    // Sparse background is valid only if the caller explicitly supplies it.
    const G::Layout sparseLayout{{}, {1, 1, 1}, {12, 3, 3}};
    const B::Request sparseClip{{{8, 0, 0}, {11, 2, 2}}, 2, {}, 77};
    const Science::SparseField sparse(12, 3, 3, 0.0f);
    const auto sparseBackground = [&](std::size_t x, std::size_t y, std::size_t z)
    {
        return F::Sample::ExtinctionPerMetre(sparse.Get(int(x), int(y), int(z)));
    };
    B::Directory extinction;
    CHECK(B::Build(sparseLayout, K::Extinction, sparseClip, sparseBackground, extinction) == B::Status::Ok);
    CHECK(extinction.CertifiesZeroCell({8, 0, 0}, K::Extinction, 77) && sparse.AllocatedBricks() == 0);
    const auto missing = [](std::size_t x, std::size_t, std::size_t)
    {
        return x == 11 ? F::Sample{} : F::Sample::EmissionCoefficient(0);
    };
    CHECK(B::Build(sparseLayout, K::Emission, sparseClip, missing, directory) == B::Status::InvalidSample);
    CHECK(directory.CertifiesZeroCell({0, 0, 0}, K::Emission, 88)); // prior directory intact

    const double minPositive = std::numeric_limits<double>::denorm_min();
    const auto tiny = [minPositive](std::size_t, std::size_t, std::size_t)
    {
        return F::Sample::EmissionCoefficient(minPositive);
    };
    B::Directory nonzero;
    CHECK(B::Build(cube, K::Emission, one, tiny, nonzero) == B::Status::Ok);
    CHECK(!nonzero.CertifiesZeroCell({1, 1, 1}, K::Emission, 88));
    const auto nonfinite = [](std::size_t, std::size_t, std::size_t)
    {
        return F::Sample::EmissionCoefficient(std::numeric_limits<double>::infinity());
    };
    CHECK(B::Build(cube, K::Emission, one, nonfinite, directory) == B::Status::InvalidSample);
    CHECK(B::Build(cube, K::Extinction, one, zeroEmission, directory) == B::Status::InvalidSample);
    CHECK(directory.SourceRevision() == 88 && directory.Kind() == K::Emission);

    unsigned budgetReads = 0;
    const auto countReads = [&](std::size_t, std::size_t, std::size_t)
    {
        ++budgetReads;
        return F::Sample::EmissionCoefficient(0);
    };
    auto limited = full;
    limited.limits.maxNodeReads = 71;
    CHECK(B::Build(layout, K::Emission, limited, countReads, directory) == B::Status::LimitExceeded);
    limited.limits.maxNodeReads = 72;
    limited.limits.maxBricks = 2;
    CHECK(B::Build(layout, K::Emission, limited, countReads, directory) == B::Status::LimitExceeded);
    CHECK(budgetReads == 0 && directory.SourceRevision() == 88);
    limited.limits.maxBricks = 3;
    CHECK(B::Build(layout, K::Emission, limited, countReads, directory) == B::Status::Ok && budgetReads == 72);
    auto invalid = full;
    invalid.cells.end[0] = 6;
    CHECK(B::Build(layout, K::Emission, invalid, countReads, directory) == B::Status::InvalidRequest);
    invalid.cells.end[0] = 0;
    CHECK(B::Build(layout, K::Emission, invalid, countReads, directory) == B::Status::InvalidRequest);
    invalid = full;
    invalid.brickCells = 0;
    CHECK(B::Build(layout, K::Emission, invalid, countReads, directory) == B::Status::InvalidRequest);
    const auto max = (std::numeric_limits<std::size_t>::max)();
    CHECK(B::Build({{}, {1, 1, 1}, {max, max, max}}, K::Emission, full, countReads, directory) != B::Status::Ok);
    CHECK(B::Build(cube, K::SignedSurface, one, countReads, directory) == B::Status::InvalidRequest);
    CHECK(budgetReads == 72 && directory.SourceRevision() == 42);

    std::printf("field_brick_bounds: %u checks passed\n", checks);
}
