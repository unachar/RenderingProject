#include "pch.h"

#include "mattersurface.h"
#include "componentmanager.h"
#include "naturalsciencecomponent.h"
#include "science/matter/mattersimulation.h"
#include "science/optics/spectral.h"
#include "gpuscene/gpuscenechanges.h"
#include "editorvisibility.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace Science
{
    namespace
    {
        struct Entry
        {
            MatterSurfaceSample Surface;
            bool Visited = false;
        };

        std::unordered_map<EntityID, Entry> surfaces;

        Rgb VisibleRadiance(double temperatureK)
        {
            std::array<double, 3> xyz{};
            for (double wavelength = 380.0; wavelength <= 780.0; wavelength += 5.0)
            {
                const auto matching = Spectral::ColorMatching(wavelength);
                const double radiance = Spectral::PlanckRadiance(wavelength, temperatureK);
                for (std::size_t channel = 0; channel < xyz.size(); ++channel)
                {
                    xyz[channel] += matching[channel] * radiance;
                }
            }
            return Spectral::XyzToLinearSrgb(xyz);
        }

        Rgb ThermalEmission(int temperatureK)
        {
            if (temperatureK < 550)
            {
                return {};
            }
            constexpr int StepK = 5;
            const int bucketK = std::clamp((temperatureK + StepK / 2) / StepK * StepK, 550, 10000);
            static const double referenceRadiance = VisibleRadiance(1800.0)[0];
            static std::unordered_map<int, Rgb> cache;
            auto [entry, inserted] = cache.try_emplace(bucketK);
            if (inserted)
            {
                const Rgb radiance = VisibleRadiance(bucketK);
                for (std::size_t channel = 0; channel < radiance.size(); ++channel)
                {
                    entry->second[channel] = (std::max)(0.0, radiance[channel] / referenceRadiance);
                }
            }
            return entry->second;
        }

        float Fraction(double part, double total)
        {
            return static_cast<float>(std::round(std::clamp(part / total, 0.0, 1.0) * 2048.0) / 2048.0);
        }

        MatterSurfaceSample BuildSample(const MatterSample& sample, bool shade, double gain)
        {
            MatterSurfaceSample result;
            double oxide = 0.0;
            double water = 0.0;
            for (const auto& species : sample.Species)
            {
                if (species.Id == "IronOxide")
                {
                    oxide += species.PhaseMassKg[0];
                }
                if (species.Id == "H2O")
                {
                    water += species.PhaseMassKg[1];
                }
            }
            const double temperatureK = std::isfinite(sample.TemperatureK) ?
                std::clamp(sample.TemperatureK, 0.0, 10000.0) : 0.0;
            const double intensity = shade && std::isfinite(gain) ? std::clamp(gain, 0.0, 100.0) * sample.Emissivity : 0.0;
            const auto radiance = intensity > 0.0 ? ThermalEmission(static_cast<int>(temperatureK)) : Rgb{};
            const auto channel = [&](std::size_t index) {
                return static_cast<float>(std::clamp(radiance[index] * intensity, 0.0, 65504.0));
            };
            result.Emission = {channel(0), channel(1), channel(2), shade ? 1.0f : 0.0f};
            result.Properties = {static_cast<float>(std::round(temperatureK)),
                Fraction(oxide, sample.PhaseMassKg[0] > 0.0 ? sample.PhaseMassKg[0] : sample.MassKg),
                Fraction(sample.PhaseMassKg[1], sample.MassKg), Fraction(water, sample.MassKg)};
            return result;
        }

        bool Same(const MatterSurfaceSample& a, const MatterSurfaceSample& b)
        {
            return DirectX::XMVector4Equal(DirectX::XMLoadFloat4(&a.Properties), DirectX::XMLoadFloat4(&b.Properties)) &&
                DirectX::XMVector4Equal(DirectX::XMLoadFloat4(&a.Emission), DirectX::XMLoadFloat4(&b.Emission));
        }
    }

    void MatterSurface::Update()
    {
        for (auto& [entity, entry] : surfaces)
        {
            entry.Visited = false;
        }
        // Gas simulated in the shared field is drawn by the froxel fog, so its mesh leaves every render path.
        std::unordered_set<uint32_t> replaced;
        const auto type = ComponentTypeTraits<NaturalScienceComponent>::value();
        for (EntityID entity : Registry::GetActiveEntities(type))
        {
            const auto& component = ComponentManager::GetComponentUnchecked<NaturalScienceComponent>(entity);
            if (MatterSimulation::UsesGasField(component.Matter))
            {
                replaced.insert(entity);
                EditorVisibility::SetReplaced(entity, true);
            }
            const auto* sample = MatterSimulation::Sample(entity);
            if (!sample || sample->MassKg <= 0.0 || component.Matter.Role != MatterRole::Substance ||
                MatterSimulation::UsesGasField(component.Matter) ||
                !ComponentManager::HasComponent<MaterialComponent>(entity))
            {
                continue;
            }
            const auto surface = BuildSample(*sample, component.Matter.RenderSurface, component.Matter.ThermalEmissionGain);
            auto [entry, inserted] = surfaces.try_emplace(entity);
            entry->second.Visited = true;
            if (inserted || !Same(entry->second.Surface, surface))
            {
                entry->second.Surface = surface;
                GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::ScienceSurface);
            }
        }
        for (auto entry = surfaces.begin(); entry != surfaces.end();)
        {
            if (entry->second.Visited)
            {
                ++entry;
                continue;
            }
            if (Registry::HasComponent(entry->first, ComponentTypeTraits<MaterialComponent>::value()))
            {
                GpuSceneChanges::Notify(entry->first, GpuSceneDirtyFlags::ScienceSurface);
            }
            entry = surfaces.erase(entry);
        }
        std::vector<uint32_t> restored;
        for (const uint32_t entity : EditorVisibility::g_Replaced)
        {
            if (!replaced.contains(entity))
            {
                restored.push_back(entity);
            }
        }
        for (const uint32_t entity : restored)
        {
            EditorVisibility::SetReplaced(entity, false);
        }
    }

    const MatterSurfaceSample* MatterSurface::Sample(EntityID entity)
    {
        const auto found = surfaces.find(entity);
        return found == surfaces.end() ? nullptr : &found->second.Surface;
    }
}
