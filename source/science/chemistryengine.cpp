#include "chemistryengine.h"

#include <algorithm>
#include <numeric>

namespace Science
{
    namespace
    {
        constexpr double CellVolumeCubicMeters =
            ChemistryEngine::CellWidthMeters * ChemistryEngine::CellWidthMeters * ChemistryEngine::DepthMeters;
        constexpr double DiffusionWeight = ChemistryEngine::DiffusivitySquareMetersPerSecond *
                                           ChemistryEngine::TimeStepSeconds /
                                           (ChemistryEngine::CellWidthMeters * ChemistryEngine::CellWidthMeters);

        // Forward Euler on a square grid preserves nonnegative concentrations below this bound.
        static_assert(DiffusionWeight > 0.0 && DiffusionWeight <= 0.25);
    }

    ChemistryEngine::ChemistryEngine()
    {
        Reset();
    }

    void ChemistryEngine::Reset()
    {
        m_CurrentField = 0;
        m_ElapsedSeconds = 0.0;
        auto& concentrations = m_Fields[m_CurrentField];
        concentrations.fill(0.0);

        constexpr int radiusInCells = 8;
        for (int y = 0; y < GridHeight; ++y)
        {
            const int offsetY = y - GridHeight / 2;
            for (int x = 0; x < GridWidth; ++x)
            {
                const int offsetX = x - GridWidth / 3;
                if (offsetX * offsetX + offsetY * offsetY <= radiusInCells * radiusInCells)
                {
                    concentrations[y * GridWidth + x] = InitialConcentrationMolesPerCubicMeter;
                }
            }
        }
    }

    void ChemistryEngine::Step()
    {
        const auto& current = GetConcentrations();
        auto& next = m_Fields[1 - m_CurrentField];
        for (int y = 0; y < GridHeight; ++y)
        {
            // Repeat the boundary cell across a wall to impose zero normal flux.
            const int topRow = std::max(y - 1, 0) * GridWidth;
            const int bottomRow = std::min(y + 1, GridHeight - 1) * GridWidth;
            const int row = y * GridWidth;
            for (int x = 0; x < GridWidth; ++x)
            {
                const double left = current[row + std::max(x - 1, 0)];
                const double right = current[row + std::min(x + 1, GridWidth - 1)];
                const double top = current[topRow + x];
                const double bottom = current[bottomRow + x];
                next[row + x] = (1.0 - 4.0 * DiffusionWeight) * current[row + x] +
                                DiffusionWeight * (left + right + top + bottom);
            }
        }

        m_CurrentField = 1 - m_CurrentField;
        m_ElapsedSeconds += TimeStepSeconds;
    }

    const ChemistryEngine::ConcentrationField& ChemistryEngine::GetConcentrations() const
    {
        return m_Fields[m_CurrentField];
    }

    ChemistryEngine::ConcentrationSummary ChemistryEngine::MeasureConcentrations() const
    {
        const auto& concentrations = GetConcentrations();
        const auto [minimum, maximum] = std::minmax_element(concentrations.begin(), concentrations.end());
        const double concentrationSum = std::accumulate(concentrations.begin(), concentrations.end(), 0.0);
        return {*minimum, *maximum, concentrationSum * CellVolumeCubicMeters};
    }

    double ChemistryEngine::GetElapsedSeconds() const
    {
        return m_ElapsedSeconds;
    }
}
