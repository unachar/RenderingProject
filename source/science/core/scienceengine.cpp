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
            AtmosphereSettings Atmosphere;
            CloudModelSettings CloudModel;
            ScienceTimeSettings Time;
            SimulationScheduler Scheduler;
            std::shared_ptr<CloudSimulation> Clouds;
            HeatSceneSettings HeatScene;
            std::shared_ptr<HeatSimulation> Heat;
            ChemistrySceneSettings ChemistryScene;
            std::shared_ptr<ChemistrySimulation> Chemistry;
            std::shared_ptr<CorrosionSimulation> Corrosion;
            LaboratorySettings Laboratory;
            std::shared_ptr<ErosionSimulation> Erosion;
            std::shared_ptr<FieldSimulation> Fields;
            std::shared_ptr<AstroBioSimulation> AstroBio;
            std::optional<AtmosphereProfile> Profile;
            ParcelAnalysis Parcel;
            AtmosphereSettings ProfileSource{};

            EngineState()
            {
                Clouds = std::make_shared<CloudSimulation>(Atmosphere, CloudModel);
                Heat = std::make_shared<HeatSimulation>(HeatScene, Atmosphere);
                Chemistry = std::make_shared<ChemistrySimulation>(ChemistryScene);
                Corrosion = std::make_shared<CorrosionSimulation>(ChemistryScene, Atmosphere);
                Erosion = std::make_shared<ErosionSimulation>(Laboratory);
                Fields = std::make_shared<FieldSimulation>(Laboratory);
                AstroBio = std::make_shared<AstroBioSimulation>(Laboratory);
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

    void ScienceEngine::Update(double wallSeconds, SimulationScheduler::TimingSink timing)
    {
        EngineState& state = State();
        state.Atmosphere.Validate();
        state.CloudModel.Validate();
        state.HeatScene.Validate();
        state.ChemistryScene.Validate();
        state.Laboratory.Validate();
        state.Time.Validate();
        state.Heat->PublishCompleted();
        state.Fields->PublishCompleted();
        state.Chemistry->PublishCompleted();
        state.Erosion->PublishCompleted();
        state.AstroBio->PublishCompleted();
        state.Scheduler.SetTimeScale(state.Time.TimeScale);
        state.Scheduler.SetPaused(state.Time.Paused);
        state.Scheduler.SetBudget(state.Time.BudgetMillisecondsPerSecond);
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
        return State().Atmosphere;
    }

    CloudModelSettings& ScienceEngine::CloudModel()
    {
        return State().CloudModel;
    }

    ScienceTimeSettings& ScienceEngine::Time()
    {
        return State().Time;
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
        return State().HeatScene;
    }

    HeatSimulation& ScienceEngine::Heat()
    {
        return *State().Heat;
    }

    ChemistrySceneSettings& ScienceEngine::ChemistryScene()
    {
        return State().ChemistryScene;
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
        return State().Laboratory;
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
        state.Atmosphere.Validate();
        if (!state.Profile || !SameSettings(state.ProfileSource, state.Atmosphere))
        {
            state.Profile.emplace(state.Atmosphere);
            state.Parcel = state.Profile->LiftSurfaceParcel();
            state.ProfileSource = state.Atmosphere;
        }
        return *state.Profile;
    }

    const ParcelAnalysis& ScienceEngine::SurfaceParcel()
    {
        Profile();
        return State().Parcel;
    }
}
