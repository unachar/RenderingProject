#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Science
{
    // Presentation model, not a replacement for the cloud microphysics solver.
    // Clock is in seconds; X/Z are metres; downwind direction rotates from +X toward +Z.
    struct WeatherFieldSettings
    {
        bool Enabled = false;
        int Seed = 1337;
        int Preset = 2; // Clear, overcast, showers, storm, fog, seeded forecast.
        float TransitionSeconds = 4.0f;
        float FrontWidthMeters = 1800.0f;
        float FrontSpeedMetersPerSecond = 8.0f;
        float ForecastSeconds = 120.0f; // Length of a weather window, not real-world forecast data.
        float WindDirectionDegrees = 30.0f;
    };

    // Camera-relative presentation of the *same* advected precipitation used by Update().
    // Two float4 registers plus a uint2, packed explicitly by the rendering host.
    struct WeatherBandSnapshot
    {
        float FieldA[4]{};          // wind axis X/Z, 1/width (m^-1), regional liquid supply
        float FieldB[4]{};          // local axial phase, reduced sine angles (rad), regional snow supply
        std::uint32_t Identity[2]{}; // seed, nearest axial PRNG cell at the observer, modulo 2^32
    };

    struct WeatherFieldSample
    {
        float CloudCoverage{}, Rain{}, Snow{}, Fog{};
        float WindX{}, WindZ{};                  // Local horizontal wind, m/s.
        float Wetness{}, Puddles{}, SnowCover{}; // Local observer's surface response; not a world-space storage map.
        float RegionalWindX{}, RegionalWindZ{};  // Never depend on the observer. Use for cloud advection.
        WeatherBandSnapshot Band{};
    };

    class WeatherField
    {
        struct Regime
        {
            double Cloud, Supply, Mist, AirSpeed;
        };

        struct Local
        {
            double Rain, Snow, Fog, Gust;
        };

        struct Domain
        {
            double Along, Across, Width, DriftSpeed, SnowFraction, Celsius;
        };

        static double Finite(double x, double fallback)
        {
            return std::isfinite(x) ? x : fallback;
        }

        static double Unit(double x)
        {
            return std::clamp(x, 0.0, 1.0);
        }

        static double Smooth(double x)
        {
            x = Unit(x);
            return x * x * (3.0 - 2.0 * x);
        }

        static double Mix(double a, double b, double x)
        {
            return a + x * (b - a);
        }

        static Regime Blend(Regime a, Regime b, double x)
        {
            return {Mix(a.Cloud, b.Cloud, x), Mix(a.Supply, b.Supply, x), Mix(a.Mist, b.Mist, x),
                    Mix(a.AirSpeed, b.AirSpeed, x)};
        }

        // Indexed PRNG: sampling one observer never consumes another observer's forecast.
        static std::uint32_t Draw(std::uint32_t seed, std::uint32_t stream)
        {
            std::uint32_t state = (seed + stream * 747796405u) * 2891336453u + 277803737u;
            std::uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 747796405u;
            return word ^ (word >> 22u);
        }

        static Regime Fixed(int preset)
        {
            constexpr Regime table[] = {{.13, 0, .006, 2.5},
                                        {.75, 0, .08, 4.5},
                                        {.70, .70, .035, 6.0},
                                        {.94, 1, .095, 12.0},
                                        {.58, 0, .81, 1.25}};
            return table[std::clamp(preset, 0, 4)];
        }

        static Regime Target(int preset, std::uint32_t seed, double t, double period)
        {
            if (preset != 5)
            {
                return Fixed(preset);
            }
            const double window = t / period;
            const auto epoch = static_cast<std::uint32_t>(std::fmod(std::floor(window), 4294967296.0));
            const auto pick = [seed](std::uint32_t i) {
                // Clear and overcast are more common than strong fronts.
                constexpr int states[] = {0, 0, 1, 1, 2, 2, 3, 4};
                return Fixed(states[Draw(seed, i) % 8u]);
            };
            const double phase = window - std::floor(window);
            return Blend(pick(epoch), pick(epoch + 1u), Smooth((phase - .68) / .32));
        }

        // Negative indices wrap just like unsigned shader arithmetic; never convert an
        // out-of-range float to uint. This also preserves seeds/cells above 2^24 on GPU.
        static std::uint32_t WrappedCell(double integralCell)
        {
            const double index = std::fmod(integralCell, 4294967296.0);
            return static_cast<std::uint32_t>(index < 0 ? index + 4294967296.0 : index);
        }

        static double Band(double phase, std::uint32_t seed, std::uint32_t base = 0)
        {
            // Each unit cell carries one compact front. The entire kernel is zero before
            // reaching a cell boundary, so changing its width/centre cannot create a seam.
            const double nearest = std::floor(phase + .5);
            const auto bits = Draw(seed, base + WrappedCell(nearest));
            const double halfWidth = .21 + .10 * (bits >> 16) / 65535.0;
            const double offset = .14 * ((bits & 65535u) / 65535.0 - .5);
            return Smooth((halfWidth - std::abs((phase - nearest) - offset)) / (halfWidth * .70));
        }

        static constexpr double Tau = 6.2831853071795864769;

        struct FrontCoordinates
        {
            double Axial, AngleA, AngleB, FallPhase;
        };

        FrontCoordinates Coordinates(const Domain& d, double travel, const Regime& r) const
        {
            const double side = d.Across / d.Width;
            return {(d.Along - travel) / (3.0 * d.Width),
                    Tau * side / 4.0 + m_PhaseB,
                    Tau * side / 1.7 - m_PhaseA,
                    r.AirSpeed * 18.0 / (3.0 * d.Width)};
        }

        WeatherBandSnapshot Snapshot(const Domain& d, double cx, double cz) const
        {
            WeatherBandSnapshot b{};
            b.Identity[0] = m_Seed;
            if (m_Regime.Supply == 0.0) return b;
            const auto p = Coordinates(d, m_Travel, m_Regime);
            const double axisPhase = p.Axial + m_PhaseA / Tau - p.FallPhase;
            const double base = std::floor(axisPhase + .5);
            b.Identity[1] = WrappedCell(base);
            b.FieldA[0] = static_cast<float>(cx);
            b.FieldA[1] = static_cast<float>(cz);
            b.FieldA[2] = static_cast<float>(1.0 / d.Width);
            b.FieldA[3] = static_cast<float>(m_Regime.Supply * (1.0 - d.SnowFraction));
            b.FieldB[0] = static_cast<float>(axisPhase - base);
            b.FieldB[1] = static_cast<float>(std::remainder(p.AngleA, Tau));
            b.FieldB[2] = static_cast<float>(std::remainder(p.AngleB, Tau));
            b.FieldB[3] = static_cast<float>(m_Regime.Supply * d.SnowFraction);
            return b;
        }

        Local At(const Domain& d, double travel, Regime r) const
        {
            // Compact, curved rain bands advect in world coordinates. A dry gap has exactly
            // zero supply; the small upstream offset places a gust ahead of the rain curtain.
            if (r.Supply == 0.0)
            {
                return {0.0, 0.0, r.Mist, r.AirSpeed};
            }
            const auto p = Coordinates(d, travel, r);
            const double bend = .13 * std::sin(p.AngleA) + .045 * std::sin(p.AngleB);
            const double phase = p.Axial + bend + m_PhaseA / Tau;
            const double curtain = Band(phase - p.FallPhase, m_Seed);
            const double precursor = Band(phase - .14, m_Seed);
            const double amount = r.Supply * curtain;
            return {amount * (1.0 - d.SnowFraction), amount * d.SnowFraction, Unit(r.Mist + .19 * amount),
                    r.AirSpeed * (1.0 + .36 * r.Supply * precursor)};
        }

        // Bounded reservoirs: dS/dt = input*(1-S) - loss*S. Constant rates have an exact
        // exponential step, including the low-delta regime. Stores are visual fractions.
        static double Reservoir(double stored, double input, double loss, double seconds)
        {
            const double k = input + loss;
            return k > 0.0 ? Unit(stored + (input / k - stored) * -std::expm1(-k * seconds)) : stored;
        }

      public:
        // Camera-relative point lookup, for occasional CPU queries such as storm events.
        // Does not advance the forecast or alter the observer's local surface reservoirs.
        static float RainBandWeightAt(const WeatherBandSnapshot& b, double dx, double dz)
        {
            // Difference between any two world points accepted by Update() lies in this range.
            if (!(b.FieldA[2] > 0) || !(std::abs(dx) <= 2e15) || !(std::abs(dz) <= 2e15)) return 0;
            const double along = (dx * b.FieldA[0] + dz * b.FieldA[1]) * b.FieldA[2] / 3.0;
            const double side = (dz * b.FieldA[0] - dx * b.FieldA[1]) * b.FieldA[2];
            const double bend = .13 * std::sin(Tau * side / 4.0 + b.FieldB[1]) +
                                .045 * std::sin(Tau * side / 1.7 + b.FieldB[2]);
            return static_cast<float>(Band(b.FieldB[0] + along + bend, b.Identity[0], b.Identity[1]));
        }

        void Reset()
        {
            *this = {};
        }

        WeatherFieldSample Update(const WeatherFieldSettings& s, double dt, double xMeters, double zMeters,
                                  float temperatureCelsius)
        {
            if (!s.Enabled)
            {
                if (m_Active)
                {
                    Reset();
                }
                return {};
            }
            constexpr double pi = 3.14159265358979323846;
            const auto seed = static_cast<std::uint32_t>(s.Seed);
            const int preset = std::clamp(s.Preset, 0, 5);
            const double transition = std::clamp(Finite(s.TransitionSeconds, 4), 0.0, 300.0);
            const double period = std::clamp(Finite(s.ForecastSeconds, 120), 2.0, 86400.0);
            // A paused editor / debugger must not replay hours of simulation in a single frame.
            const double elapsed = std::clamp(Finite(dt, 0), 0.0, 1.0);
            const double yaw = std::remainder(Finite(s.WindDirectionDegrees, 30), 360.0) * (pi / 180.0);
            const double cx = std::cos(yaw), cz = std::sin(yaw);
            const double x = std::clamp(Finite(xMeters, 0), -1e15, 1e15);
            const double z = std::clamp(Finite(zMeters, 0), -1e15, 1e15);
            const double celsius = std::clamp(Finite(temperatureCelsius, 15), -100.0, 70.0);
            // Near-surface temperature gives a continuous rain/snow partition, not a wet-bulb solver.
            const Domain d{x * cx + z * cz,
                           -x * cz + z * cx,
                           std::clamp(Finite(s.FrontWidthMeters, 1800), 25.0, 1000000.0),
                           std::clamp(Finite(s.FrontSpeedMetersPerSecond, 8), 0.0, 120.0),
                           1.0 - Smooth((celsius + 1.0) / 3.0),
                           celsius};
            if (!m_Active || seed != m_Seed)
            {
                Reset();
                m_Active = true;
                m_Seed = seed;
                m_PhaseA = Draw(seed, 71u) * (2 * pi / 4294967296.0);
                m_PhaseB = Draw(seed, 103u) * (2 * pi / 4294967296.0);
                m_Regime = Target(preset, seed, 0, period);
            }
            if (transition == 0)
            {
                m_Regime = Target(preset, seed, m_Seconds, period);
            }
            const int n = static_cast<int>(std::ceil(elapsed * 8.0)); // at most eight steps; usually just one
            const double h = n ? elapsed / n : 0.0;
            const double relax = transition > 0 ? -std::expm1(-h / transition) : 1.0;
            for (int i = 0; i < n; ++i)
            {
                const Regime goal = Target(preset, seed, m_Seconds + .5 * h, period);
                const Regime next = Blend(m_Regime, goal, relax);
                const Local air = At(d, m_Travel + .5 * h * d.DriftSpeed, Blend(m_Regime, next, .5));
                const double thawRate = (std::max)(0.0, d.Celsius) * .002 + air.Rain * .008;
                const double liquid = air.Rain + m_Snow * thawRate * 3.0;
                const double drying = .011 + .0011 * air.Gust + .017 * (1.0 - m_Regime.Cloud);
                m_Snow = Reservoir(m_Snow, air.Snow * .032, thawRate, h);
                m_Wet = Reservoir(m_Wet, .30 * liquid, drying, h);
                m_Puddles = Reservoir(m_Puddles, .052 * liquid, .40 * drying, h);
                m_Seconds += h;
                m_Travel += h * d.DriftSpeed;
                m_Regime = next;
            }
            if (transition == 0)
            {
                m_Regime = Target(preset, seed, m_Seconds, period);
            }
            const Local air = At(d, m_Travel, m_Regime);
            return {float(m_Regime.Cloud),
                    float(air.Rain),
                    float(air.Snow),
                    float(air.Fog),
                    float(air.Gust * cx),
                    float(air.Gust * cz),
                    float(m_Wet),
                    float(m_Puddles),
                    float(m_Snow),
                    float(m_Regime.AirSpeed * cx),
                    float(m_Regime.AirSpeed * cz),
                    Snapshot(d, cx, cz)};
        }

      private:
        bool m_Active{};
        std::uint32_t m_Seed{};
        Regime m_Regime{};
        double m_Seconds{}, m_Travel{}, m_PhaseA{}, m_PhaseB{}, m_Wet{}, m_Puddles{}, m_Snow{};
    };
}
