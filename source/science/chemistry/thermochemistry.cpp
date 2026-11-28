#include "thermochemistry.h"

#include <algorithm>
#include <cmath>

namespace Science
{
    namespace
    {
        struct ShomateRange
        {
            double Low, High;
            double A, B, C, D, E, F, G, H;
        };

        struct SpeciesData
        {
            std::string_view Name;
            double MolarMass;
            double FormationEnthalpy; // ΔfH°(298.15 K) [kJ/mol]
            ShomateRange Ranges[3];
            int RangeCount;
        };

        // NIST Chemistry WebBook, Gas Phase Heat Capacity (Shomate Equation), Chase 1998。
        // 水（気体）の最低温度範囲は 500 K からなので、それ未満は 500–1700 K の式を外挿する（生成物は高温でしか使わない）。
        constexpr SpeciesData kSpecies[GasSpeciesCount] = {
            {"CH₄", 16.043e-3, -74.87,
             {{298.0, 1300.0, -0.703029, 108.4773, -42.52157, 5.862788, 0.678565, -76.84376, 158.7163, -74.87310},
              {1300.0, 6000.0, 85.81217, 11.26467, -2.114146, 0.138190, -26.42221, -153.5327, 224.4143, -74.87310}},
             2},
            {"O₂", 31.998e-3, 0.0,
             {{100.0, 700.0, 31.32234, -20.23531, 57.86644, -36.50624, -0.007374, -8.903471, 246.7945, 0.0},
              {700.0, 2000.0, 30.03235, 8.772972, -3.988133, 0.788313, -0.741599, -11.32468, 236.1663, 0.0},
              {2000.0, 6000.0, 20.91111, 10.72071, -2.020498, 0.146449, 9.245722, 5.337651, 237.6185, 0.0}},
             3},
            {"N₂", 28.014e-3, 0.0,
             {{100.0, 500.0, 28.98641, 1.853978, -9.647459, 16.63537, 0.000117, -8.671914, 226.4168, 0.0},
              {500.0, 2000.0, 19.50583, 19.88705, -8.598535, 1.369784, 0.527601, -4.935202, 212.3900, 0.0},
              {2000.0, 6000.0, 35.51872, 1.128728, -0.196103, 0.014662, -4.553760, -18.97091, 224.9810, 0.0}},
             3},
            {"CO₂", 44.009e-3, -393.52,
             {{298.0, 1200.0, 24.99735, 55.18696, -33.69137, 7.948387, -0.136638, -403.6075, 228.2431, -393.5224},
              {1200.0, 6000.0, 58.16639, 2.720074, -0.492289, 0.038844, -6.447293, -425.9186, 263.6125, -393.5224}},
             2},
            {"H₂O", 18.015e-3, -241.83,
             {{500.0, 1700.0, 30.09200, 6.832514, 6.793435, -2.534480, 0.082139, -250.8810, 223.3967, -241.8264},
              {1700.0, 6000.0, 41.96426, 8.622053, -1.499780, 0.098119, -11.15764, -272.1797, 219.7809, -241.8264}},
             2},
        };

        const ShomateRange& RangeFor(const SpeciesData& data, double temperature)
        {
            for (int index = 0; index < data.RangeCount; ++index)
            {
                if (temperature <= data.Ranges[index].High)
                {
                    return data.Ranges[index];
                }
            }
            return data.Ranges[data.RangeCount - 1];
        }

        const SpeciesData& Data(GasSpecies species)
        {
            return kSpecies[static_cast<size_t>(species)];
        }
    }

    std::string_view Thermochemistry::Name(GasSpecies species)
    {
        return Data(species).Name;
    }

    double Thermochemistry::MolarMass(GasSpecies species)
    {
        return Data(species).MolarMass;
    }

    double Thermochemistry::MolarHeatCapacity(GasSpecies species, double temperatureKelvin)
    {
        const ShomateRange& r = RangeFor(Data(species), temperatureKelvin);
        const double t = temperatureKelvin / 1000.0;
        return r.A + r.B * t + r.C * t * t + r.D * t * t * t + r.E / (t * t);
    }

    double Thermochemistry::MolarEnthalpy(GasSpecies species, double temperatureKelvin)
    {
        const SpeciesData& data = Data(species);
        const ShomateRange& r = RangeFor(data, temperatureKelvin);
        const double t = temperatureKelvin / 1000.0;
        // H − H°298 [kJ/mol]
        const double sensible =
            r.A * t + r.B * t * t / 2.0 + r.C * t * t * t / 3.0 + r.D * t * t * t * t / 4.0 - r.E / t + r.F - r.H;
        return 1000.0 * (data.FormationEnthalpy + sensible);
    }

    double MixtureEnthalpy(const SpeciesAmounts& amounts, double temperatureKelvin)
    {
        double total = 0.0;
        for (size_t index = 0; index < GasSpeciesCount; ++index)
        {
            total += amounts[index] * Thermochemistry::MolarEnthalpy(static_cast<GasSpecies>(index), temperatureKelvin);
        }
        return total;
    }

    double TemperatureFromEnthalpy(const SpeciesAmounts& amounts, double enthalpy, double guessKelvin)
    {
        double temperature = std::clamp(guessKelvin, 200.0, 5900.0);
        for (int iteration = 0; iteration < 50; ++iteration)
        {
            double capacity = 0.0;
            for (size_t index = 0; index < GasSpeciesCount; ++index)
            {
                capacity += amounts[index] * Thermochemistry::MolarHeatCapacity(static_cast<GasSpecies>(index), temperature);
            }
            const double residual = MixtureEnthalpy(amounts, temperature) - enthalpy;
            const double next = std::clamp(temperature - residual / capacity, 200.0, 5900.0);
            if (std::fabs(next - temperature) < 1.0e-9)
            {
                return next;
            }
            temperature = next;
        }
        return temperature;
    }
}
