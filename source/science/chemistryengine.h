#pragma once

#include <array>
#include <cstddef>

namespace Science
{
    class ChemistryEngine
    {
    public:
        static constexpr int GridWidth = 64;
        static constexpr int GridHeight = 48;
        static constexpr double CellWidthMeters = 0.00025;
        static constexpr double DepthMeters = 0.001;
        static constexpr double TemperatureKelvin = 298.15;
        // Castillo and Garza, Table I, aqueous NaCl at mole fraction 1.75e-4.
        static constexpr double DiffusivitySquareMetersPerSecond = 1.65e-9;
        static constexpr double InitialConcentrationMolesPerCubicMeter = 10.0;
        static constexpr double TimeStepSeconds = 5.0;

        using ConcentrationField = std::array<double, GridWidth * GridHeight>;

        struct ConcentrationSummary
        {
            double MinimumMolesPerCubicMeter;
            double MaximumMolesPerCubicMeter;
            double TotalMoles;
        };

        ChemistryEngine();
        void Reset();
        void Step();

        // The returned field is valid as the current state until Reset or Step.
        const ConcentrationField& GetConcentrations() const;
        ConcentrationSummary MeasureConcentrations() const;
        double GetElapsedSeconds() const;

    private:
        std::array<ConcentrationField, 2> m_Fields{};
        std::size_t m_CurrentField = 0;
        double m_ElapsedSeconds = 0.0;
    };
}
