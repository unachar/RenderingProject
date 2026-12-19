#include "rendering/field/planetmaterial.h"
#include "rendering/field/planetfield.h"
#include "rendering/field/planetrelief.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace F = UnifiedField;
namespace M = F::PlanetMaterial;
namespace P = F::PlanetField;
static unsigned checks;
static void Check(bool condition, int line)
{
    ++checks;
    if (!condition)
    {
        std::fprintf(stderr, "planet_material: failure at line %d\n", line);
        std::exit(EXIT_FAILURE);
    }
}
#define CHECK(condition) Check((condition), __LINE__)

static M::Inputs Input(double h, double up, double temperature, double moisture)
{
    return {h, up, F::Sample::TemperatureKelvin(temperature), F::Sample::MoistureMassFraction(moisture)};
}

static M::Result Evaluate(const M::Inputs& in, const M::Settings& cfg = {})
{
    M::Result result;
    CHECK(M::Evaluate(in, cfg, result) == M::Status::Ok);
    const auto w = result.weights;
    CHECK(w.rock >= 0 && w.rock <= 1 && w.snow >= 0 && w.snow <= 1 &&
          w.sand >= 0 && w.sand <= 1 && w.soil >= 0 && w.soil <= 1);
    CHECK(std::abs(w.rock + w.snow + w.sand + w.soil - 1) < 5e-16);
    CHECK(result.material.IsValid() && result.material.kind == F::FieldKind::Material);
    return result;
}

static F::Vec3 Add(F::Vec3 a, F::Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static F::Vec3 Mul(F::Vec3 a, double t) { return {a.x * t, a.y * t, a.z * t}; }
static F::Vec3 Cross(F::Vec3 a, F::Vec3 b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
static double Dot(F::Vec3 a, F::Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static F::Vec3 Unit(F::Vec3 a) { return Mul(a, 1.0 / std::hypot(a.x, a.y, a.z)); }

static constexpr double EarthRadius = 6371000.0;

static M::Inputs FromRelief(F::Vec3 d, std::uint32_t seed)
{
    d = Unit(d);
    const double h = PlanetRelief::EarthLike(d, seed);
    const F::Vec3 tangent = Unit(Cross(std::abs(d.y) < 0.9 ? F::Vec3{0, 1, 0} : F::Vec3{1, 0, 0}, d));
    const auto bitangent = Cross(d, tangent);
    const auto surface = [seed](F::Vec3 p)
    {
        p = Unit(p);
        return Mul(p, EarthRadius + PlanetRelief::EarthLike(p, seed));
    };
    const auto derivative = [&](F::Vec3 axis)
    {
        constexpr double angle = 2e-5;
        return Add(surface(Add(d, Mul(axis, angle))), Mul(surface(Add(d, Mul(axis, -angle))), -1));
    };
    const auto normal = Unit(Cross(derivative(tangent), derivative(bitangent)));
    // These imposed test climate inputs are not an atmospheric simulation.
    const double kelvin = 308.0 - 48.0 * std::abs(d.y) - 0.006 * (std::max)(h, 0.0);
    const double waterFraction = 0.002 + 0.02 * (0.5 + 0.5 * d.x) * (1 - 0.5 * std::abs(d.y));
    return Input(h, std::clamp(Dot(normal, d), -1.0, 1.0), kelvin, waterFraction);
}

int main()
{
    const M::Settings cfg;
    const auto rock = Evaluate(Input(1500, 0.4, 250, 0.04));
    CHECK(rock.weights.rock == 1 && rock.material.material == cfg.materials.rock);
    const auto cliff = Evaluate(Input(-15, -0.5, 320, 0.0));
    CHECK(cliff.weights.rock == 1 && cliff.material.material == cfg.materials.rock);
    const auto snow = Evaluate(Input(2000, 1, 250, 0.02));
    CHECK(snow.weights.snow == 1 && snow.material.material == cfg.materials.snow);
    const auto mountainDesert = Evaluate(Input(2000, 1, 250, 0.0));
    CHECK(mountainDesert.weights.snow == 0 && mountainDesert.weights.soil == 1);
    const auto bed = Evaluate(Input(-80, 1, 250, 0.03));
    CHECK(bed.weights.snow == 0 && bed.weights.soil == 1 && bed.material.material == cfg.materials.soil);
    for (const double h : {-2, 0, 2})
    {
        const auto shore = Evaluate(Input(h, 1, 285, 0.03));
        CHECK(shore.weights.sand == 1 && shore.material.material == cfg.materials.sand);
    }
    const auto desert = Evaluate(Input(100, 1, 318, 0.001));
    CHECK(desert.weights.sand == 1 && desert.material.material == cfg.materials.sand);
    const auto coolDry = Evaluate(Input(100, 1, 286, 0.001));
    CHECK(coolDry.weights.soil == 1 && coolDry.material.material == cfg.materials.soil);
    const auto hotWet = Evaluate(Input(100, 1, 318, 0.05));
    CHECK(hotWet.weights.soil == 1 && hotWet.material.material == cfg.materials.soil);

    const auto half = Evaluate(Input(2000, 1, 268.15, 0.02));
    CHECK(std::abs(half.weights.snow - 0.5) < 1e-12);
    double oldSnow = 1;
    for (unsigned i = 0; i <= 100; ++i)
    {
        const auto w = Evaluate(Input(250, 0.83, 257 + 0.25 * i, 0.015)).weights;
        CHECK(w.snow <= oldSnow + 1e-15);
        if (i > 0)
            CHECK(oldSnow - w.snow < 0.03);
        oldSnow = w.snow;
    }

    M::Settings tie = cfg;
    tie.rockDotUp = {0, 1};
    tie.materials = {101, 102, 103, 104};
    const auto eq = Evaluate(Input(600, 0.5, 285, 0.04), tie);
    CHECK(eq.weights.rock == 0.5 && eq.weights.soil == 0.5);
    CHECK(eq.material.material == 101); // rock beats soil on an exact tie.
    const auto coastalTie = Evaluate(Input(4, 0.5, 285, 0.04), tie);
    CHECK(coastalTie.weights.rock == 0.5 && coastalTie.weights.sand == 0.5 && coastalTie.material.material == 101);

    // The near-water snow line and the sandy shore can both be active at
    // a slope transition; none consumes area already assigned to another.
    M::Settings overlappingPotential = tie;
    overlappingPotential.snowLandElevationMetres = {0, 4};
    const auto mixed = Evaluate(Input(2, 0.5, 250, 0.03), overlappingPotential);
    CHECK(mixed.weights.rock == 0.5 && mixed.weights.snow == 0.25 &&
          mixed.weights.sand == 0.25 && mixed.weights.soil == 0);
    CHECK(mixed.material.material == 101);

    auto prior = snow;
    const double inf = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    auto bogus = Input(nan, 1, 270, 0.001);
    CHECK(M::Evaluate(bogus, cfg, prior) == M::Status::InvalidInput);
    CHECK(M::Evaluate(Input(0, 1.00001, 280, 0.02), cfg, prior) == M::Status::InvalidInput);
    CHECK(M::Evaluate(Input(0, -1.00001, 280, 0.02), cfg, prior) == M::Status::InvalidInput);
    CHECK(M::Evaluate(Input(0, 1, -10, 0.02), cfg, prior) == M::Status::InvalidInput);
    CHECK(M::Evaluate(Input(0, 1, 280, 1.01), cfg, prior) == M::Status::InvalidInput);
    bogus = Input(100, 1, 275, 0.01);
    bogus.temperature = F::Sample::PressurePascal(275);
    CHECK(M::Evaluate(bogus, cfg, prior) == M::Status::InvalidInput);
    bogus = Input(100, 1, 275, 0.01);
    bogus.moisture = F::Sample::Density(0.01);
    CHECK(M::Evaluate(bogus, cfg, prior) == M::Status::InvalidInput);

    auto malformed = cfg;
    malformed.rockDotUp = {0.9, 0.9};
    CHECK(M::Evaluate(Input(100, 1, 275, 0.01), malformed, prior) == M::Status::InvalidSettings);
    malformed = cfg;
    malformed.snowTemperatureKelvin = {270, inf};
    CHECK(M::Evaluate(Input(100, 1, 275, 0.01), malformed, prior) == M::Status::InvalidSettings);
    malformed = cfg;
    malformed.desertMoistureFraction = {0.01, 1.1};
    CHECK(M::Evaluate(Input(100, 1, 275, 0.01), malformed, prior) == M::Status::InvalidSettings);
    malformed = cfg;
    malformed.materials.soil = malformed.materials.snow;
    CHECK(M::Evaluate(Input(100, 1, 275, 0.01), malformed, prior) == M::Status::InvalidSettings);
    malformed.materials.soil = 0;
    CHECK(M::Evaluate(Input(100, 1, 275, 0.01), malformed, prior) == M::Status::InvalidSettings);
    CHECK(prior.weights.snow == 1 && prior.material.material == cfg.materials.snow);

    std::array<unsigned, 4> seen{};
    constexpr std::uint32_t seed = 412u;
    constexpr unsigned samples = 240;
    const P::Planet earth{EarthRadius, PlanetRelief::MaxHeightMetres, seed, 0};
    for (unsigned i = 0; i < samples; ++i)
    {
        const double y = -1 + (2.0 * i + 1) / samples;
        const double azimuth = 2.399963229728653 * i;
        const double ring = std::sqrt(1 - y * y);
        const F::Vec3 d{ring * std::cos(azimuth), y, ring * std::sin(azimuth)};
        const auto in = FromRelief(d, seed);
        CHECK(in.elevationMetres >= PlanetRelief::MinHeightMetres &&
              in.elevationMetres <= PlanetRelief::MaxHeightMetres);
        const auto result = Evaluate(in);
        const auto again = Evaluate(FromRelief(d, seed));
        CHECK(again.material.material == result.material.material && again.weights.rock == result.weights.rock &&
              again.weights.snow == result.weights.snow && again.weights.sand == result.weights.sand &&
              again.weights.soil == result.weights.soil);
        const auto id = result.material.material;
        CHECK(id >= 1 && id <= seen.size());
        ++seen[id - 1];

        if (i % 20 == 0)
        {
            const auto positioned = Mul(Unit(d), EarthRadius + in.elevationMetres + 50);
            const auto nearby = earth.SampleAt(positioned, [](F::Vec3 direction, std::uint32_t s)
            {
                const auto local = FromRelief(direction, s);
                return P::Elevation{local.elevationMetres, Evaluate(local).material.material};
            });
            CHECK(nearby.IsValid() && nearby.material == id && std::abs(nearby.value - 50) < 1e-5);
        }
    }
    // The Earth's low-frequency relief may not make cliffs at these samples;
    // exposed-rock dominance is separately verified with an actual steep input.
    CHECK(seen[1] > 0 && seen[2] > 0 && seen[3] > 0);
    std::printf("planet_material: %u checks passed (EarthLike dominance: rock %u, snow %u, sand %u, soil %u)\n",
                checks, seen[0], seen[1], seen[2], seen[3]);
}
