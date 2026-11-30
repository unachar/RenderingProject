#include "scienceengine.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>

namespace Science
{
    namespace
    {
        struct EngineState
        {
            SceneSimulationSettings Project;
            SceneSimulationSettings Runtime;
            bool SceneControlled = false;
            SimulationScheduler Scheduler;
            std::shared_ptr<CloudSimulation> Clouds;
            std::shared_ptr<HeatSimulation> Heat;
            std::shared_ptr<ChemistrySimulation> Chemistry;
            std::shared_ptr<CorrosionSimulation> Corrosion;
            std::shared_ptr<ErosionSimulation> Erosion;
            std::shared_ptr<FieldSimulation> Fields;
            std::shared_ptr<AstroBioSimulation> AstroBio;
            std::optional<AtmosphereProfile> Profile;
            ParcelAnalysis Parcel;
            AtmosphereSettings ProfileSource{};

            EngineState()
            {
                Clouds = std::make_shared<CloudSimulation>(Runtime.Atmosphere, Runtime.Clouds);
                Heat = std::make_shared<HeatSimulation>(Runtime.Heat, Runtime.Atmosphere);
                Chemistry = std::make_shared<ChemistrySimulation>(Runtime.Chemistry);
                Corrosion = std::make_shared<CorrosionSimulation>(Runtime.Chemistry, Runtime.Atmosphere);
                Erosion = std::make_shared<ErosionSimulation>(Runtime.Laboratory);
                Fields = std::make_shared<FieldSimulation>(Runtime.Laboratory);
                AstroBio = std::make_shared<AstroBioSimulation>(Runtime.Laboratory);
                // 無効な系は Advance の先頭ですぐ戻るので、登録しておいても負荷はほとんどない
                Scheduler.Register(Clouds);
                Scheduler.Register(Heat);
                Scheduler.Register(Chemistry);
                Scheduler.Register(Corrosion);
                Scheduler.Register(Erosion);
                Scheduler.Register(Fields);
                Scheduler.Register(AstroBio);
            }
        };

        EngineState& State()
        {
            static EngineState state;
            return state;
        }

        SceneSimulationSettings& EffectiveSettings()
        {
            auto& state = State();
            return state.SceneControlled ? state.Runtime : state.Project;
        }

        bool SameSettings(const AtmosphereSettings& a, const AtmosphereSettings& b)
        {
            return std::memcmp(&a, &b, sizeof(AtmosphereSettings)) == 0;
        }
    }

    void ScienceTimeSettings::Validate()
    {
        TimeScale = std::clamp(std::isfinite(TimeScale) ? TimeScale : 30.0f, 0.0f, 600.0f);
        BudgetMillisecondsPerSecond =
            std::clamp(std::isfinite(BudgetMillisecondsPerSecond) ? BudgetMillisecondsPerSecond : 50.0f, 0.0f, 1000.0f);
    }

    void ScienceEngine::Update(double wallSeconds, SimulationScheduler::TimingSink timing,
                               const SceneSimulationSettings* scene)
    {
        EngineState& state = State();
        state.SceneControlled = scene != nullptr;
        auto& settings = state.Runtime;
        settings = scene ? *scene : state.Project;
        settings.Atmosphere.Validate();
        settings.Clouds.Validate();
        settings.Heat.Validate();
        settings.Chemistry.Validate();
        settings.Laboratory.Validate();
        settings.Time.Validate();
        if (!scene)
        {
            state.Project = settings;
        }
        state.Heat->PublishCompleted();
        state.Fields->PublishCompleted();
        state.Chemistry->PublishCompleted();
        state.Erosion->PublishCompleted();
        state.AstroBio->PublishCompleted();
        state.Scheduler.SetTimeScale(settings.Time.TimeScale);
        state.Scheduler.SetPaused(settings.Time.Paused);
        state.Scheduler.SetBudget(settings.Time.BudgetMillisecondsPerSecond);
        state.Scheduler.Update(wallSeconds, timing);
    }

    void ScienceEngine::Shutdown()
    {
        // 計算スレッドの完了を待つ。静的破棄の順序に依存せず、終了処理の中で止める。
        State().Clouds->WaitForIdle();
        State().Heat->WaitForIdle();
        State().Fields->WaitForIdle();
        State().Chemistry->WaitForIdle();
        State().Erosion->WaitForIdle();
        State().AstroBio->WaitForIdle();
    }

    AtmosphereSettings& ScienceEngine::Atmosphere()
    {
        return EffectiveSettings().Atmosphere;
    }

    SceneSimulationSettings& ScienceEngine::ProjectSettings()
    {
        return State().Project;
    }

    bool ScienceEngine::HasSceneSettings()
    {
        return State().SceneControlled;
    }

    CloudModelSettings& ScienceEngine::CloudModel()
    {
        return EffectiveSettings().Clouds;
    }

    ScienceTimeSettings& ScienceEngine::Time()
    {
        return EffectiveSettings().Time;
    }

    SimulationScheduler& ScienceEngine::Scheduler()
    {
        return State().Scheduler;
    }

    CloudSimulation& ScienceEngine::Clouds()
    {
        return *State().Clouds;
    }

    HeatSceneSettings& ScienceEngine::HeatScene()
    {
        return EffectiveSettings().Heat;
    }

    HeatSimulation& ScienceEngine::Heat()
    {
        return *State().Heat;
    }

    ChemistrySceneSettings& ScienceEngine::ChemistryScene()
    {
        return EffectiveSettings().Chemistry;
    }

    ChemistrySimulation& ScienceEngine::Chemistry()
    {
        return *State().Chemistry;
    }

    CorrosionSimulation& ScienceEngine::Corrosion()
    {
        return *State().Corrosion;
    }

    LaboratorySettings& ScienceEngine::Laboratory()
    {
        return EffectiveSettings().Laboratory;
    }

    ErosionSimulation& ScienceEngine::Erosion()
    {
        return *State().Erosion;
    }

    FieldSimulation& ScienceEngine::Fields()
    {
        return *State().Fields;
    }

    AstroBioSimulation& ScienceEngine::AstroBio()
    {
        return *State().AstroBio;
    }

    const AtmosphereProfile& ScienceEngine::Profile()
    {
        EngineState& state = State();
        auto& atmosphere = Atmosphere();
        atmosphere.Validate();
        if (!state.Profile || !SameSettings(state.ProfileSource, atmosphere))
        {
            state.Profile.emplace(atmosphere);
            state.Parcel = state.Profile->LiftSurfaceParcel();
            state.ProfileSource = atmosphere;
        }
        return *state.Profile;
    }

    const ParcelAnalysis& ScienceEngine::SurfaceParcel()
    {
        Profile();
        return State().Parcel;
    }
}
