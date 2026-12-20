#include "../source/rendering/field/fieldvolumeintervals.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

namespace U = UnifiedField;
namespace G = U::FieldGrid;
namespace B = U::FieldBrickBounds;
namespace R = U::FieldVolumeRay;
namespace C = U::FieldVolumeIntervals;
using Span = R::CertifiedEmptyInterval;

namespace
{
    unsigned checks = 0;
    void Check(bool condition, int line)
    {
        ++checks;
        if (!condition)
        {
            std::fprintf(stderr, "field_volume_intervals: failure at line %d\n", line);
            std::exit(EXIT_FAILURE);
        }
    }
#define CHECK(x) Check((x), __LINE__)

    constexpr std::uint64_t Revision = 78;
    const G::Layout Layout{{0, 0, 0}, {1, 1, 1}, {25, 5, 5}};
    const B::Request Request{{{0, 0, 0}, {24, 4, 4}}, 4, {}, Revision};

    U::Sample Extinction(std::size_t i, std::size_t, std::size_t)
    {
        return U::Sample::ExtinctionPerMetre(i == 10 ? .4 : 0.0);
    }
    U::Sample Emission(std::size_t i, std::size_t, std::size_t)
    {
        return U::Sample::EmissionCoefficient(i == 18 ? 7.0 : 0.0);
    }

    void CheckMain(const B::Directory& ext, const B::Directory& em)
    {
        const R::Ray ray{{0, 2, 2}, {7, 0, 0}};
        std::vector<Span> spans;
        CHECK(C::Build(ext, em, Revision, ray, {0, 24}, {}, spans) == C::Status::Ok);
        CHECK(spans.size() == 3);
        CHECK(spans[0].range.nearMetres == 0 && spans[0].range.farMetres == 8);
        CHECK(spans[1].range.nearMetres == 12 && spans[1].range.farMetres == 16);
        CHECK(spans[2].range.nearMetres == 20 && spans[2].range.farMetres == 24);

        const G::Domain domain(Layout);
        unsigned calls = 0;
        const auto evaluate = [&](U::Vec3 p)
        {
            ++calls;
            R::OpticalSample m;
            m.extinction = domain.Linear(p, U::FieldKind::Extinction, G::Boundary::Reject, Extinction);
            m.emission = domain.Linear(p, U::FieldKind::Emission, G::Boundary::Reject, Emission);
            return m;
        };
        VolumeOptics::Result dense, accelerated;
        CHECK(R::Integrate(ray, {0, 24}, {.5, 64}, evaluate, 2., dense) == R::Status::Ok);
        CHECK(calls == 48);
        calls = 0;
        CHECK(R::Integrate(ray, {0, 24}, {.5, 64}, evaluate, 2., accelerated, {spans.data(), spans.size()}) == R::Status::Ok);
        CHECK(calls == 16);
        CHECK(dense.mediumRadiance > 1 && dense.transmittance < 1);
        CHECK(dense.transmittance == accelerated.transmittance && dense.mediumRadiance == accelerated.mediumRadiance &&
              dense.radiance == accelerated.radiance);

        CHECK(C::Build(ext, em, Revision, {{24, 0, 4}, {-1, 0, 0}}, {0, 24}, {}, spans) == C::Status::Ok);
        CHECK(spans.size() == 3);
        CHECK(spans[0].range.nearMetres == 0 && spans[0].range.farMetres == 4);
        CHECK(spans[1].range.nearMetres == 8 && spans[1].range.farMetres == 12);
        CHECK(spans[2].range.nearMetres == 16 && spans[2].range.farMetres == 24);
        CHECK(C::Build(ext, em, Revision, {{0, -1, 0}, {1, 0, 0}}, {0, 24}, {}, spans) == C::Status::Ok);
        CHECK(spans.empty());
        CHECK(C::Build(ext, em, Revision, {{0, 0, 0}, {1, 0, 0}}, {3.0, 3.0}, {}, spans) == C::Status::Ok);
        CHECK(spans.empty());
    }

    void CheckOblique(const B::Directory& ext, const B::Directory& em)
    {
        const G::Domain domain(Layout);
        std::vector<Span> spans;
        unsigned nonempty = 0;
        // Sample deterministic oblique rays crossing brick and lattice boundaries.
        for (int i = 1; i <= 100; ++i)
        {
            const R::Ray ray{{-1, -1.5 + .015 * i, .5 + .008 * i}, {2, .2 + .025 * i, .15}};
            U::Vec3 unit;
            CHECK(R::Detail::Normalize(ray.direction, unit));
            CHECK(C::Build(ext, em, Revision, ray, {0, 40}, {}, spans) == C::Status::Ok);
            nonempty += !spans.empty();
            double previous = 0;
            for (const auto& span : spans)
            {
                CHECK(span.range.nearMetres >= previous && span.range.farMetres > span.range.nearMetres &&
                      span.range.farMetres <= 40.0);
                CHECK(span.extinctionUpperPerMetre == 0.0 && span.emissionUpperPerMetre == 0.0);
                for (unsigned j = 0; j <= 32; ++j)
                {
                    const double t = j == 32 ? span.range.farMetres :
                        std::fma(j / 32.0, span.range.farMetres - span.range.nearMetres, span.range.nearMetres);
                    const U::Vec3 p = R::Detail::Point(ray.origin, unit, t);
                    CHECK(domain.Linear(p, U::FieldKind::Extinction, G::Boundary::Reject, Extinction).value == 0.0);
                    CHECK(domain.Linear(p, U::FieldKind::Emission, G::Boundary::Reject, Emission).value == 0.0);
                }
                previous = span.range.farMetres;
            }
        }
        CHECK(nonempty > 50);
    }

    void CheckValidation(const B::Directory& ext, const B::Directory& em)
    {
        const R::Ray ray{{0, 2, 2}, {1, 0, 0}};
        std::vector<Span> spans{{{91., 92.}, 0, 0}};
        CHECK(C::Build(ext, em, Revision - 1, ray, {0, 24}, {}, spans) == C::Status::IncompatibleDirectories);
        CHECK(C::Build(em, ext, Revision, ray, {0, 24}, {}, spans) == C::Status::IncompatibleDirectories);
        CHECK(C::Build(B::Directory{}, em, Revision, ray, {0, 24}, {}, spans) == C::Status::IncompatibleDirectories);
        CHECK(C::Build(ext, em, Revision, ray, {0, 24}, {1, 20}, spans) == C::Status::BudgetExceeded);
        CHECK(C::Build(ext, em, Revision, ray, {0, 24}, {100, 2}, spans) == C::Status::BudgetExceeded);
        CHECK(C::Build(ext, em, Revision, {{0,0,0}, {0,0,0}}, {0, 24}, {}, spans) == C::Status::InvalidInput);
        const double inf = std::numeric_limits<double>::infinity();
        CHECK(C::Build(ext, em, Revision, ray, {0, inf}, {}, spans) == C::Status::InvalidInput);
        CHECK(C::Build(ext, em, Revision, ray, {2, 1}, {}, spans) == C::Status::InvalidInput);

        B::Directory wrong;
        auto altered = Request;
        altered.brickCells = 3;
        CHECK(B::Build(Layout, U::FieldKind::Emission, altered, Emission, wrong) == B::Status::Ok);
        CHECK(C::Build(ext, wrong, Revision, ray, {0, 24}, {}, spans) == C::Status::IncompatibleDirectories);
        auto shifted = Layout;
        shifted.origin.x = -.1;
        CHECK(B::Build(shifted, U::FieldKind::Emission, Request, Emission, wrong) == B::Status::Ok);
        CHECK(C::Build(ext, wrong, Revision, ray, {0, 24}, {}, spans) == C::Status::IncompatibleDirectories);
        CHECK(spans.size() == 1 && spans[0].range.nearMetres == 91 && spans[0].range.farMetres == 92);
    }
}

int main()
{
    B::Directory ext, em;
    CHECK(B::Build(Layout, U::FieldKind::Extinction, Request, Extinction, ext) == B::Status::Ok);
    CHECK(B::Build(Layout, U::FieldKind::Emission, Request, Emission, em) == B::Status::Ok);
    CheckMain(ext, em);
    CheckOblique(ext, em);
    CheckValidation(ext, em);
    std::printf("field_volume_intervals: %u checks passed\n", checks);
}
