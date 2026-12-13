// CPU projection of the exact CloudMedium.hlsli UVs, using shader-width floats.
// From a VS x64 developer prompt: python tools/test_cloud_wind_phase.py [--legacy]
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>

#ifdef CLOUD_WIND_LEGACY
namespace CloudWind
{
    struct Motion { double X = 0, Z = 0, Travel = 0; };
    struct Direction { float X = 0, Z = 0; };
    inline Direction Advance(Motion& wind, float x, float z, float speed, float dt)
    {
        const double length = std::sqrt(double(x)*x + double(z)*z);
        const double delta = std::isfinite(dt) ? std::clamp(dt, 0.0f, 1.0f) : 0;
        Direction d{};
        if (length > 0.000001) {
            d = {float(x/length), float(z/length)};
            wind.X += double(d.X)*speed*delta;
            wind.Z += double(d.Z)*speed*delta;
        }
        wind.Travel += std::abs(double(speed))*delta;
        return d;
    }
    inline float OldPhase(double x) { return float(x - std::floor(x)); }
    inline std::array<float, 4> ProceduralOffsets(Motion w, float base, float detail)
    {
        return {OldPhase(w.X*base), OldPhase(w.Z*base), OldPhase(w.X*detail*1.15), OldPhase(w.Z*detail*1.15)};
    }
    inline std::array<float, 2> Evolution(Motion w, float base, float detail)
    {
        return {OldPhase(w.Travel*base*0.85), OldPhase(w.Travel*detail*0.45)};
    }
    inline std::array<float, 4> SimulationOffsets(double x, double z, double width, double metersPerUnit, float detail)
    {
        return {OldPhase(x/width), OldPhase(z/width), OldPhase(x/metersPerUnit*detail), OldPhase(z/metersPerUnit*detail)};
    }
}
#else
#include "../source/rendering/cloud/cloudwind.h"
#endif

namespace
{
    struct Scale { float Base, Detail; };
    constexpr std::array<Scale, 4> layers{{{0.006f, 0.04f}, {0.04122f, 0.178f}, {0.01947f, 0.3369f}, {0.00471f, 0.022f}}};
    // Unwrapped double reference + shader float projection of the same samples.
    // The effects below are independent of the uploaded time or advection period.
    template <class F>
    std::array<F, 12> Uvs(Scale layer, int i, std::array<F,4> wind, std::array<F,2> phase)
    {
        const F q = static_cast<F>(i);
        const F x = F(-893.37), y = F(627.255), z = F(1913.34);
        const F shearX = F(.017), shearZ = F(-.034);
        const F bx = x * layer.Base + q * F(.173) - (wind[0] + shearX);
        const F by = y * layer.Base + q * F(.367) - phase[0] * F(.65);
        const F bz = z * layer.Base + q * F(.619) - (wind[1] + shearZ);
        return {bx, by, bz,
                bx * F(.58) + phase[0] * F(.31), by * F(.58) - phase[0] * F(.95), bz * F(.58) - phase[0] * F(.23),
                bx * F(.43) - phase[0] * F(.27) + F(.37), by * F(.43) - phase[0] * F(.55) + F(.71),
                bz * F(.43) + phase[0] * F(.39) + F(.53),
                x * layer.Detail + q * F(.173) - (wind[2] + shearX),
                y * layer.Detail + q * F(.367) - phase[1] * F(.85),
                z * layer.Detail + q * F(.619) - (wind[3] + shearZ)};
    }
    auto Reference(CloudWind::Motion w, unsigned layer)
    {
        auto s = layers[layer];
        return Uvs<double>(s, layer, {w.X*s.Base, w.Z*s.Base, w.X*s.Detail*1.15, w.Z*s.Detail*1.15},
                           {w.Travel*layers[0].Base*.85, w.Travel*layers[0].Detail*.45});
    }
    auto Actual(CloudWind::Motion w, unsigned layer)
    {
        const auto s = layers[layer];
        return Uvs<float>(s, layer, CloudWind::ProceduralOffsets(w, s.Base, s.Detail),
                          CloudWind::Evolution(w, layers[0].Base, layers[0].Detail));
    }
    double PeriodicDistance(double a, double b)
    {
        return std::abs(std::remainder(a-b, 1.0));
    }
    double MaxError(CloudWind::Motion wind)
    {
        double worst = 0;
        for (unsigned layer = 0; layer < layers.size(); ++layer) {
            const auto expected = Reference(wind, layer);
            const auto actual = Actual(wind, layer);
            for (size_t i = 0; i < expected.size(); ++i)
                worst = std::max(worst, PeriodicDistance(actual[i], expected[i]));
        }
        return worst;
    }
    double SeamError(CloudWind::Motion before, CloudWind::Motion after)
    {
        double worst = 0;
        for (unsigned layer = 0; layer < layers.size(); ++layer) {
            const auto a = Actual(before, layer), b = Actual(after, layer);
            for (size_t i = 0; i < a.size(); ++i)
                worst = std::max(worst, PeriodicDistance(a[i], b[i]));
        }
        return worst;
    }
    double SimError(double drift)
    {
        constexpr double width = 17371, unit = 3.741, coord = -21.725;
        constexpr float scale = 0.078138f;
        auto phases = CloudWind::SimulationOffsets(drift, -drift, width, unit, scale);
        const double actual[6]{0.2f - phases[0], 0.3f - phases[1],
                              float(coord) - phases[2], float(coord) - phases[3],
                              (float(coord) - phases[2])*2.83f + .31f, (float(coord) - phases[3])*2.83f + .13f};
        const double x = coord - drift / unit * scale, z = coord + drift / unit * scale;
        const double expected[6]{0.2 - drift/width, 0.3 + drift/width, x, z, x*2.83 + .31, z*2.83 + .13};
        double worst = 0;
        for (int i = 0; i < 6; ++i)
            worst = std::max(worst, PeriodicDistance(actual[i], expected[i]));
        return worst;
    }
}

int main()
{
    constexpr double tolerance = .0015; // < 0.05 detail texel
    double seam = 0;
    for (const auto layer : layers) {
        for (const double direction : {-1.0, 1.0}) {
            for (const double cycles : {.5, 1.0, 2.0, 49.5, 50.0, 100.0, 1000.0, 14000.0}) {
                const double position = cycles / layer.Base * direction;
                seam = std::max(seam, SeamError({position-0.00001,-position+0.00001,13},
                                                {position+0.00001,-position-0.00001,13}));
            }
        }
    }
    for (const auto rate : {layers[0].Base * .85, layers[0].Detail * .45}) {
        for (const double cycles : {1.0, 10.0, 20.0, 999.5, 1000.0, 2000.0, 3000.0, 101000.0}) {
            const double travel = cycles / rate;
            seam = std::max(seam, SeamError({37,-23,travel-0.00001}, {37,-23,travel+0.00001}));
        }
    }
    double precision = 0, sim = 0;
    for (unsigned i = 0; i < 2500; ++i) {
        const double time = i * 37.125;
        const double displacement = 1.37621 * time;
        precision = std::max(precision, MaxError({displacement, -.32452*displacement, time*71.193}));
        sim = std::max(sim, SimError(displacement));
        sim = std::max(sim, SimError(-displacement));
    }
    CloudWind::Motion wind{13,-7,27};
    const auto initial = wind;
    const auto coast = CloudWind::Advance(wind, 0, 0, 48, .5f);
    const bool zeroDirection = coast.X == 0 && coast.Z == 0 && wind.X == initial.X && wind.Z == initial.Z &&
                               wind.Travel == initial.Travel;
    const double beforeStop = wind.Travel;
    CloudWind::Advance(wind, -2, 1, 0, .25f);
    const bool zeroSpeed = wind.X == initial.X && wind.Z == initial.Z && wind.Travel == beforeStop;
    CloudWind::Advance(wind, -2, 1, 48, std::numeric_limits<float>::quiet_NaN());
    const bool invalidDelta = wind.X == initial.X && wind.Z == initial.Z && wind.Travel == beforeStop;
    CloudWind::Advance(wind, -2, 1, 8, .5f);
    const bool motion = wind.X < initial.X && wind.Z > initial.Z && wind.Travel == beforeStop + 4;
    std::printf("worst temporal seam %.8f UV; long-run oracle %.8f UV; simulation billow %.8f UV\n",
                seam, precision, sim);
    std::printf("zero direction %s; zero speed %s; invalid dt %s; resumes %s\n",
                zeroDirection ? "OK" : "FAIL", zeroSpeed ? "OK" : "FAIL", invalidDelta ? "OK" : "FAIL",
                motion ? "OK" : "FAIL");
    return seam < tolerance && precision < tolerance && sim < tolerance &&
           zeroDirection && zeroSpeed && invalidDelta && motion ? 0 : 1;
}
