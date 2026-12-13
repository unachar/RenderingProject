// Standalone CPU regression. Run from the repository root for the substance database.
// Use Release x64 include paths; compile with /Gy and link with /OPT:REF along with
// mattersimulation.cpp, gasfield.cpp, phasecurve.cpp, substances.cpp, matterreactions.cpp,
// reactionkinetics.cpp, thermochemistry.cpp, ecs.cpp, componentmanager.cpp, world.cpp and jsoncpp's lib_json sources.
// Link with the project's Release x64 library paths and user32.lib (engine headers use pragma autolink).
#include "pch.h"
#include "componentmanager.h"
#include "modelmanager.h"
#include "renderbenchmark.h"
#include "renderingvalidation.h"
#include "science/matter/mattersimulation.h"
#include "science/presentation/naturalsciencecomponent.h"
#include "unaapi.h"

std::string Una::ApiCatalog::MakeDefaultScriptCode() { return {}; }
bool RenderBenchmark::IsEnabled() { return false; }
bool RenderingValidation::IsEnabled() { return false; }
// Fixtures use Transform bounds and have no renderer or imported model.
StaticModelResource* ModelManager::GetStaticModel(int) { std::abort(); }

namespace
{
    void Check(bool passed, const char* message)
    {
        if (!passed)
        {
            std::fprintf(stderr, "%s\n", message);
            std::exit(1);
        }
    }

    void AddMatter(EntityID entity, bool gas, double temperature)
    {
        Science::NaturalScienceComponent component;
        component.Matter.InitialState = gas ? Science::MatterState::Gas : Science::MatterState::Solid;
        component.Matter.Substance = gas ? "Air" : "Iron";
        component.Matter.TemperatureK = temperature;
        // Keep distinct temperatures without advancing the gas field.
        component.Matter.GasVolume.DomainScale = 1.0;
        component.Matter.GasVolume.Resolution = 8;
        ComponentManager::AddComponent(entity, ComponentTypeTraits<TransformComponent>::value(),
                                        ComponentTypeTraits<Science::NaturalScienceComponent>::value());
        ComponentManager::GetComponentUnchecked<Science::NaturalScienceComponent>(entity) = std::move(component);
    }

    void TestIdentity(bool gas, bool restore)
    {
        using Science::MatterSimulation;
        Registry::Init();
        MatterSimulation::Update(0.0, false);
        const EntityID old = Registry::CreateEntity();
        AddMatter(old, gas, 320.0);
        MatterSimulation::Update(0.0, gas);
        const auto* first = MatterSimulation::Sample(old);
        Check(first && std::abs(first->TemperatureK - 320.0) < 0.1, "Initial sample not initialized correctly");

        Registry::DestroyEntity(old);
        const bool destroyedStillSampled = MatterSimulation::Sample(old) != nullptr;
        EntityID replacement;
        if (restore)
        {
            Check(Registry::RestoreEntity(old), "Restore failed");
            replacement = old;
        }
        else
        {
            replacement = Registry::CreateEntity();
        }
        Check(replacement == old, "Fixture did not recycle the entity ID");
        AddMatter(replacement, gas, 360.0);
        Check(!MatterSimulation::Sample(replacement), "Replacement read the old owner's matter before Update");
        Check(!destroyedStillSampled, "Sample remained visible for a destroyed entity");
        MatterSimulation::Update(0.0, gas);
        const auto* latest = MatterSimulation::Sample(replacement);
        Check(latest && std::abs(latest->TemperatureK - 360.0) < 0.1, "Replacement did not get its own sample after Update");

        if (gas)
        {
            MatterSimulation::Update(0.0, false);
            Check(!MatterSimulation::Sample(replacement), "Gas sample survived transition out of Play");
        }
    }
}

int main()
{
    TestIdentity(false, false);
    TestIdentity(true, true);
    std::puts("Matter sample entity identity tests passed");
}
