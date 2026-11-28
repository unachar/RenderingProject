#include "chemistrysimulation.h"

#include "science/core/unitsystem.h"

#include <algorithm>
#include <cmath>

namespace Science
{
    namespace
    {
        float Bounded(float value, float fallback, float low, float high)
        {
            return std::clamp(std::isfinite(value) ? value : fallback, low, high);
        }
        // 1 回の更新で進める反応拡散の時間の上限（重い設定で描画が止まらないように）
        constexpr double MaxPatternTimePerUpdate = 200.0;
        constexpr double OneAtmosphere = 101325.0;
    }

    void ChemistrySceneSettings::Validate()
    {
        PatternCells = std::clamp(PatternCells / 32 * 32, 64, 256);
        Feed = Bounded(Feed, 0.035f, 0.0f, 0.1f);
        Kill = Bounded(Kill, 0.060f, 0.0f, 0.1f);
        PatternTimePerSecond = Bounded(PatternTimePerSecond, 200.0f, 0.0f, 2000.0f);
        EquivalenceRatio = Bounded(EquivalenceRatio, 1.0f, 0.3f, 3.0f);
        InitialKelvin = Bounded(InitialKelvin, 1200.0f, 300.0f, 2000.0f);
        CombustionTimeScale = Bounded(CombustionTimeScale, 1.0e-3f, 1.0e-6f, 1.0f);
        SulfurDioxideDeposition = Bounded(SulfurDioxideDeposition, 5.0f, 0.0f, 200.0f);
        ChlorideDeposition = Bounded(ChlorideDeposition, 3.0f, 0.0f, 1500.0f);
        CorrosionDaysPerSecond = Bounded(CorrosionDaysPerSecond, 30.0f, 0.0f, 3650.0f);
        FurnaceCelsius = Bounded(FurnaceCelsius, 1000.0f, 20.0f, 1200.0f);
        OxidationMinutesPerSecond = Bounded(OxidationMinutesPerSecond, 1.0f, 0.0f, 600.0f);
    }

    ChemistrySimulation::ChemistrySimulation(const ChemistrySceneSettings& settings) : m_Settings(settings)
    {
    }

    void ChemistrySimulation::Reset(const ChemistrySceneSettings& settings)
    {
        m_Pattern = ReactionDiffusion(settings.PatternCells, settings.PatternCells);
        m_Pattern.SeedCenter(std::max(4, settings.PatternCells / 12));
        m_Reactor.Reset(settings.EquivalenceRatio, settings.InitialKelvin, OneAtmosphere);
        m_BuiltCells = settings.PatternCells;
        m_BuiltEquivalence = settings.EquivalenceRatio;
        m_BuiltInitialKelvin = settings.InitialKelvin;
    }

    void ChemistrySimulation::Advance(double wallSeconds)
    {
        if (!m_Settings.ReactionDiffusionEnabled && !m_Settings.CombustionEnabled)
        {
            m_QueuedSeconds = 0.0;
            return;
        }
        m_QueuedSeconds += wallSeconds;
        if (m_Job.Pending())
        {
            return;
        }
        const ChemistrySceneSettings settings = m_Settings;
        const double seconds = m_QueuedSeconds;
        const bool reset = m_ResetRequested;
        m_Job.Start([this, settings, seconds, reset] {
            return Solve(settings, seconds, reset);
        });
        m_QueuedSeconds = 0.0;
        m_ResetRequested = false;
    }

    void ChemistrySimulation::PublishCompleted()
    {
        m_Job.Publish(m_Latest);
    }

    void ChemistrySimulation::WaitForIdle()
    {
        m_Job.WaitForIdle();
    }

    ChemistrySimulation::Snapshot ChemistrySimulation::Solve(const ChemistrySceneSettings& settings, double seconds,
                                                              bool reset)
    {
        const bool changed = m_BuiltCells != settings.PatternCells || m_BuiltEquivalence != settings.EquivalenceRatio ||
                             m_BuiltInitialKelvin != settings.InitialKelvin;
        if (reset || changed)
        {
            Reset(settings);
        }
        Snapshot snapshot;
        if (settings.ReactionDiffusionEnabled)
        {
            GrayScottParameters parameters;
            parameters.Feed = settings.Feed;
            parameters.Kill = settings.Kill;
            m_Pattern.Advance(std::min(settings.PatternTimePerSecond * seconds, MaxPatternTimePerUpdate), parameters);
            snapshot.Pattern = m_Pattern.SliceV();
        }
        if (settings.CombustionEnabled)
        {
            m_Reactor.Advance(seconds * settings.CombustionTimeScale);
        }
        snapshot.Reactor = m_Reactor;
        return snapshot;
    }

    CorrosionSimulation::CorrosionSimulation(const ChemistrySceneSettings& settings, const AtmosphereSettings& atmosphere)
        : m_Settings(settings), m_Atmosphere(atmosphere)
    {
    }

    CorrosionEnvironment CorrosionSimulation::Environment() const
    {
        CorrosionEnvironment environment;
        environment.TemperatureCelsius = m_Atmosphere.SurfaceTemperatureCelsius;
        environment.RelativeHumidityPercent = m_Atmosphere.SurfaceRelativeHumidityPercent;
        environment.SulfurDioxideDeposition = m_Settings.SulfurDioxideDeposition;
        environment.ChlorideDeposition = m_Settings.ChlorideDeposition;
        return environment;
    }

    void CorrosionSimulation::Advance(double wallSeconds)
    {
        if (!m_Settings.CorrosionEnabled)
        {
            return;
        }
        if (m_ResetRequested)
        {
            m_Steel.Reset();
            m_Silicon.Reset();
            m_ExposedDays = 0.0;
            m_FurnaceMinutes = 0.0;
            m_ResetRequested = false;
        }
        const double days = m_Settings.CorrosionDaysPerSecond * wallSeconds;
        m_Steel.Expose(Environment(), Units::CelsiusToKelvin(m_Atmosphere.SurfaceTemperatureCelsius), days * 86400.0);
        m_ExposedDays += days;
        const double minutes = m_Settings.OxidationMinutesPerSecond * wallSeconds;
        m_Silicon.Expose(Environment(), Units::CelsiusToKelvin(m_Settings.FurnaceCelsius), minutes * 60.0);
        m_FurnaceMinutes += minutes;
        ++m_Revision;
    }
}
