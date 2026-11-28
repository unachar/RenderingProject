#include "heatsimulation.h"

#include "science/core/unitsystem.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Science
{
    namespace
    {
        // 1 回の更新で進める刻みの上限。超えた分は捨てて、描画を止めない。
        constexpr int MaxStepsPerUpdate = 400;

        bool SameScene(const HeatSceneSettings& a, const HeatSceneSettings& b)
        {
            // 形と初期状態に関わる値だけを比べる（発熱・対流・日射・倍率は実行中に変えてよい）。
            return a.CellsPerSide == b.CellsPerSide && a.CellMeters == b.CellMeters && a.SlabMaterial == b.SlabMaterial &&
                   a.BlockMaterial == b.BlockMaterial && a.BlockCelsius == b.BlockCelsius;
        }

        MaterialId ValidMaterial(MaterialId id, MaterialId fallback)
        {
            const int value = static_cast<int>(id);
            // 空気は固体として置けない。
            return value >= 0 && value < static_cast<int>(MaterialId::Air) ? id : fallback;
        }
    }

    void HeatSceneSettings::Validate()
    {
        const auto bounded = [](float value, float fallback, float low, float high) {
            return std::clamp(std::isfinite(value) ? value : fallback, low, high);
        };
        CellsPerSide = std::clamp(CellsPerSide, 8, 48);
        CellMeters = bounded(CellMeters, 0.02f, 0.001f, 1.0f);
        SlabMaterial = ValidMaterial(SlabMaterial, MaterialId::Granite);
        BlockMaterial = ValidMaterial(BlockMaterial, MaterialId::Water);
        BlockCelsius = bounded(BlockCelsius, -10.0f, -150.0f, 1000.0f);
        HeaterWatts = bounded(HeaterWatts, 150.0f, 0.0f, 100000.0f);
        ConvectionCoefficient = bounded(ConvectionCoefficient, 10.0f, 0.0f, 1000.0f);
        SolarIrradiance = bounded(SolarIrradiance, 0.0f, 0.0f, 1400.0f);
        TimeScale = bounded(TimeScale, 1.0f, 0.0f, 1000.0f);
    }

    HeatSimulation::HeatSimulation(const HeatSceneSettings& settings, const AtmosphereSettings& atmosphere)
        : m_Settings(settings), m_Atmosphere(atmosphere)
    {
    }

    HeatEnvironment HeatSimulation::Environment() const
    {
        HeatEnvironment environment;
        environment.AmbientKelvin = Units::CelsiusToKelvin(m_Atmosphere.SurfaceTemperatureCelsius);
        environment.RelativeHumidity = m_Atmosphere.SurfaceRelativeHumidityPercent / 100.0;
        environment.ConvectionCoefficient = m_Settings.ConvectionCoefficient;
        environment.SolarIrradiance = m_Settings.SolarIrradiance;
        return environment;
    }

    void HeatSimulation::Build()
    {
        const int n = m_Settings.CellsPerSide;
        m_Grid = HeatGrid(n, n, n, m_Settings.CellMeters);
        const double ambient = Units::CelsiusToKelvin(m_Atmosphere.SurfaceTemperatureCelsius);
        const double block = Units::CelsiusToKelvin(m_Settings.BlockCelsius);
        const int slab = std::max(2, n / 6);
        const int blockLow = n / 3;
        const int blockHigh = n - n / 3;
        const int blockTop = slab + (blockHigh - blockLow);
        for (int z = 0; z < n; ++z)
        {
            for (int y = 0; y < n; ++y)
            {
                for (int x = 0; x < n; ++x)
                {
                    if (y < slab)
                    {
                        m_Grid.SetCell(x, y, z, m_Settings.SlabMaterial, ambient);
                    }
                    else if (y < blockTop && x >= blockLow && x < blockHigh && z >= blockLow && z < blockHigh)
                    {
                        m_Grid.SetCell(x, y, z, m_Settings.BlockMaterial, block);
                    }
                }
            }
        }
        // 下面は地面に置いた断熱面。発熱は板の下面中央の 2×2 セルに配る。
        m_Grid.SetBoundary(2, HeatBoundary::Adiabatic);
        m_Built = m_Settings;
        m_DroppedSeconds = 0.0;
        m_Grid.BeginValidation();
    }

    void HeatSimulation::Advance(double simulatedSeconds)
    {
        if (!m_Settings.Enabled)
        {
            return;
        }
        if (m_ResetRequested || !SameScene(m_Built, m_Settings) || m_Grid.SizeX() == 0)
        {
            Build();
            m_ResetRequested = false;
        }
        const int n = m_Grid.SizeX();
        const int center = n / 2;
        const double heater = m_Settings.HeaterWatts / 4.0;
        for (int z = center - 1; z <= center; ++z)
        {
            for (int x = center - 1; x <= center; ++x)
            {
                m_Grid.SetHeater(x, 0, z, heater);
            }
        }
        const double requested = simulatedSeconds * m_Settings.TimeScale;
        const double advanced = m_Grid.Advance(requested, Environment(), MaxStepsPerUpdate);
        m_DroppedSeconds += std::max(requested - advanced, 0.0);
    }
}
