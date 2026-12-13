#include "pch.h"

#include "mattersimulation.h"
#include "gasfield.h"
#include "phasecurve.h"
#include "substances.h"
#include "componentmanager.h"
#include "modelmanager.h"
#include "science/chemistry/matterreactions.h"
#include "science/presentation/naturalsciencecomponent.h"
#include "transformmath.h"

#include <DirectXCollision.h>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <limits>
#include <unordered_map>

namespace Science
{
    namespace
    {
        constexpr double StefanBoltzmann = 5.670374419e-8;
        // The scene environment is an open reservoir. This volume only bounds what one step can exchange with it.
        constexpr double SceneEnvironmentVolumeM3 = 1000.0;
        constexpr double StepSeconds = 1.0 / 60.0;

        struct Constituent
        {
            const SubstanceDefinition* Definition;
            PhaseCurve Curve;
        };

        struct MatterBody
        {
            Registry::EntityRef Owner;
            uint64_t Instance = 0;
            MatterSettings Source; // Component settings, used to detect edits.
            MatterSettings Settings; // Settings the body was built from. Environments derive a gas mixture.
            bool Environment = false;
            // The scene environment is an open reservoir. Its state returns to this sample every step.
            bool Reservoir = false;
            MatterSample ReservoirSample;
            MatterSample Sample;
            DirectX::BoundingBox Bounds;
            const SubstanceDefinition* Definition = nullptr;
            std::vector<Constituent> Constituents;
            std::vector<double> Transitions;
        };

        std::unordered_map<EntityID, MatterBody> bodies;
        // Used when the scene has no NaturalScience entity with the scene-environment role.
        MatterBody defaultEnvironment;
        bool defaultEnvironmentReady = false;
        uint64_t topologyStamp = 0;
        uint64_t nextInstance = 0;
        double accumulator = 0.0;
        double droppedSeconds = 0.0;
        bool wasPlaying = false;
        MatterBalance balance;

        double Setting(double overrideValue, double preset)
        {
            return overrideValue > 0.0 ? overrideValue : preset;
        }

        double EnthalpyAt(const MatterBody& body, double temperatureK, bool upper)
        {
            double energy = 0.0;
            for (std::size_t index = 0; index < body.Constituents.size(); ++index)
            {
                const auto& interval = IntervalAt(body.Constituents[index].Curve, temperatureK, upper);
                energy += body.Sample.Species[index].MassKg * SpecificEnthalpy(interval, temperatureK);
            }
            return energy;
        }

        const MatterSettings& PropertySettings(const MatterBody& body, const Constituent& constituent)
        {
            static const MatterSettings preset{};
            return constituent.Definition == body.Definition ? body.Settings : preset;
        }

        void Evaluate(MatterBody& body)
        {
            auto& sample = body.Sample;
            double lowerK = 0.0;
            // Curves without phase transitions keep the full-curve reference, so 0 K is not always 0 J.
            double lowerEnergy = EnthalpyAt(body, 0.0, false);
            double temperatureK = 0.0;
            double phaseFraction = 1.0;
            bool found = false;
            for (const double transitionK : body.Transitions)
            {
                const double below = EnthalpyAt(body, transitionK, false);
                if (sample.EnthalpyJ <= below && below > lowerEnergy)
                {
                    const double ratio = (sample.EnthalpyJ - lowerEnergy) / (below - lowerEnergy);
                    temperatureK = std::lerp(lowerK, transitionK, std::clamp(ratio, 0.0, 1.0));
                    phaseFraction = 0.0;
                    found = true;
                    break;
                }
                const double above = EnthalpyAt(body, transitionK, true);
                if (sample.EnthalpyJ <= above && above > below)
                {
                    temperatureK = transitionK;
                    phaseFraction = std::clamp((sample.EnthalpyJ - below) / (above - below), 0.0, 1.0);
                    found = true;
                    break;
                }
                lowerEnergy = above;
                lowerK = transitionK;
            }
            if (!found)
            {
                double capacity = 0.0;
                for (std::size_t index = 0; index < body.Constituents.size(); ++index)
                {
                    const auto& curve = body.Constituents[index].Curve;
                    capacity += sample.Species[index].MassKg * curve.Intervals[curve.Count - 1].SpecificHeat;
                }
                temperatureK = lowerK + (std::max)(0.0, sample.EnthalpyJ - lowerEnergy) / capacity;
            }

            sample.TemperatureK = temperatureK;
            sample.MassKg = 0.0;
            sample.PhaseMassKg = {};
            sample.VolumeM3 = 0.0;
            double emissivityMass = 0.0;
            for (std::size_t index = 0; index < body.Constituents.size(); ++index)
            {
                auto& species = sample.Species[index];
                const auto& constituent = body.Constituents[index];
                species.PhaseMassKg = {};
                const auto phaseBefore = IntervalAt(constituent.Curve, temperatureK, false).Phase;
                const auto phaseAfter = IntervalAt(constituent.Curve, temperatureK, true).Phase;
                const double massAfter = phaseFraction * species.MassKg;
                species.PhaseMassKg[static_cast<std::size_t>(phaseBefore)] = species.MassKg - massAfter;
                species.PhaseMassKg[static_cast<std::size_t>(phaseAfter)] += massAfter;
                sample.MassKg += species.MassKg;
                emissivityMass += species.MassKg * constituent.Definition->Emissivity;
                for (std::size_t phase = 0; phase < species.PhaseMassKg.size(); ++phase)
                {
                    const double mass = species.PhaseMassKg[phase];
                    sample.PhaseMassKg[phase] += mass;
                    if (mass > 0.0)
                    {
                        const auto properties = EvaluateProperties(*constituent.Definition, PropertySettings(body, constituent),
                            static_cast<MatterState>(phase), (std::max)(temperatureK, 1.0), sample.PressurePa);
                        if (properties.DensityKgM3 > 0.0)
                        {
                            sample.VolumeM3 += mass / properties.DensityKgM3;
                        }
                    }
                }
            }
            sample.DensityKgM3 = sample.VolumeM3 > 0.0 ? sample.MassKg / sample.VolumeM3 : 0.0;
            sample.Emissivity = std::clamp(Setting(body.Settings.Emissivity, emissivityMass / sample.MassKg), 0.0, 1.0);
        }

        DirectX::BoundingBox GetBounds(EntityID entity)
        {
            DirectX::BoundingBox bounds({0.0f, 0.0f, 0.0f}, {0.5f, 0.5f, 0.5f});
            if (ComponentManager::HasComponent<StaticModelComponent>(entity))
            {
                const auto& model = ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity);
                if (auto* resource = ModelManager::GetStaticModel(model.ModelId))
                {
                    bounds = {resource->GetAabbCenter(), resource->GetAabbExtents()};
                }
            }
            if (ComponentManager::HasComponent<MeshComponent>(entity))
            {
                const auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(entity);
                if (mesh.HasLocalBounds)
                {
                    bounds = {mesh.LocalBoundsCenter, mesh.LocalBoundsExtents};
                }
            }
            if (ComponentManager::HasComponent<AABBComponent>(entity))
            {
                const auto& collider = ComponentManager::GetComponentUnchecked<AABBComponent>(entity);
                bounds = {collider.Center, collider.Extents};
            }
            DirectX::BoundingBox world;
            const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
            bounds.Transform(world, TransformMath::World(transform));
            return world;
        }

        std::size_t FindConstituent(const MatterBody& body, const SubstanceDefinition& definition)
        {
            const auto found = std::find_if(body.Constituents.begin(), body.Constituents.end(), [&](const Constituent& item) {
                return item.Definition == &definition;
            });
            return static_cast<std::size_t>(found - body.Constituents.begin());
        }

        bool EnsureConstituent(MatterBody& body, const SubstanceDefinition& definition, MatterState phase)
        {
            const auto existing = FindConstituent(body, definition);
            if (existing != body.Constituents.size())
            {
                const auto& curve = body.Constituents[existing].Curve;
                return std::any_of(curve.Intervals.begin(), curve.Intervals.begin() + curve.Count,
                    [&](const PhaseInterval& interval) { return interval.Phase == phase; });
            }
            MatterSettings settings;
            if (&definition == body.Definition)
            {
                settings = body.Settings;
            }
            settings.InitialState = phase;
            settings.PhaseTransition = body.Settings.PhaseTransition;
            const PhaseCurve curve = BuildCurve(definition, settings, body.Sample.PressurePa);
            if (std::none_of(curve.Intervals.begin(), curve.Intervals.begin() + curve.Count,
                [&](const PhaseInterval& interval) { return interval.Phase == phase; }))
            {
                return false;
            }
            body.Constituents.push_back({&definition, curve});
            body.Sample.Species.push_back({definition.Id});
            for (std::size_t index = 1; index < curve.Count; ++index)
            {
                const double temperature = curve.Intervals[index].StartK;
                const auto position = std::lower_bound(body.Transitions.begin(), body.Transitions.end(), temperature);
                if (position == body.Transitions.end() || *position != temperature)
                {
                    body.Transitions.insert(position, temperature);
                }
            }
            return true;
        }

        bool InitializeBody(MatterBody& body, const MatterSettings& settings, const DirectX::BoundingBox& bounds)
        {
            body = {};
            body.Definition = SubstanceDatabase::FindMatterPreset(settings.Substance);
            body.Settings = settings;
            auto& sample = body.Sample;
            sample.TemperatureK = std::clamp(settings.TemperatureK, 1.0, 30000.0);
            sample.PressurePa = std::clamp(settings.PressurePa, 1.0, 1e9);
            double fractionSum = 0.0;
            double weightedVolume = 0.0;
            double weightedEnthalpy = 0.0;
            const auto add = [&](const std::string& id, double fraction, MatterState phase) {
                const auto* definition = SubstanceDatabase::FindMatterPreset(id);
                if (!definition || !EnsureConstituent(body, *definition, phase))
                {
                    return false;
                }
                const auto index = FindConstituent(body, *definition);
                const auto& constituent = body.Constituents[index];
                const auto properties = EvaluateProperties(*definition, PropertySettings(body, constituent),
                    phase, sample.TemperatureK, sample.PressurePa);
                if (properties.DensityKgM3 <= 0.0)
                {
                    return false;
                }
                const auto& curve = constituent.Curve;
                const auto interval = std::find_if(curve.Intervals.begin(), curve.Intervals.begin() + curve.Count,
                    [&](const PhaseInterval& item) { return item.Phase == phase; });
                weightedEnthalpy += fraction * (std::max)(0.0, SpecificEnthalpy(*interval, sample.TemperatureK));
                weightedVolume += fraction / properties.DensityKgM3;
                fractionSum += fraction;
                sample.Species[index].MassKg += fraction;
                return true;
            };
            const auto& composition = settings.Composition.empty() && body.Definition ? body.Definition->Composition :
                settings.Composition;
            if (composition.empty() && !add(settings.Substance, 1.0, settings.InitialState))
            {
                return false;
            }
            for (const auto& fraction : composition)
            {
                const auto phase = fraction.PhaseOverride < 0 ? settings.InitialState :
                    static_cast<MatterState>((std::min)(fraction.PhaseOverride, 2));
                if (fraction.MassFraction > 0.0 &&
                    (!std::isfinite(fraction.MassFraction) || !add(fraction.Id, fraction.MassFraction, phase)))
                {
                    return false;
                }
            }
            if (fractionSum <= 0.0 || weightedVolume <= 0.0 || !std::isfinite(fractionSum))
            {
                return false;
            }
            const double geometryVolume = 8.0 * bounds.Extents.x * bounds.Extents.y * bounds.Extents.z;
            const double mass = Setting(settings.MassKg, Setting(settings.VolumeM3, geometryVolume) * fractionSum / weightedVolume);
            if (mass <= 0.0 || !std::isfinite(mass))
            {
                return false;
            }
            for (auto& species : sample.Species)
            {
                species.MassKg = mass * (species.MassKg / fractionSum);
            }
            sample.EnthalpyJ = mass * weightedEnthalpy / fractionSum;
            Evaluate(body);
            return true;
        }

        double Capacity(const MatterBody& body)
        {
            double capacity = 0.0;
            for (std::size_t index = 0; index < body.Constituents.size(); ++index)
            {
                const auto& curve = body.Constituents[index].Curve;
                for (std::size_t part = 0; part < curve.Count; ++part)
                {
                    const auto& interval = curve.Intervals[part];
                    capacity += body.Sample.Species[index].PhaseMassKg[static_cast<std::size_t>(interval.Phase)] *
                        interval.SpecificHeat;
                }
            }
            return capacity;
        }

        double Conductivity(const MatterBody& body)
        {
            double result = 0.0;
            for (std::size_t index = 0; index < body.Constituents.size(); ++index)
            {
                const auto& constituent = body.Constituents[index];
                const auto& species = body.Sample.Species[index];
                for (std::size_t phase = 0; phase < species.PhaseMassKg.size(); ++phase)
                {
                    const auto properties = EvaluateProperties(*constituent.Definition, PropertySettings(body, constituent),
                        static_cast<MatterState>(phase), (std::max)(1.0, body.Sample.TemperatureK), body.Sample.PressurePa);
                    result += species.PhaseMassKg[phase] * properties.ConductivityWPerMK;
                }
            }
            return result / body.Sample.MassKg;
        }

        double ContactArea(const MatterBody& a, const MatterBody& b)
        {
            const auto& x = a.Bounds;
            const auto& y = b.Bounds;
            const auto overlap = [](double centerA, double extentA, double centerB, double extentB) {
                return (std::min)(centerA + extentA, centerB + extentB) - (std::max)(centerA - extentA, centerB - extentB);
            };
            std::array<double, 3> widths{
                overlap(x.Center.x, x.Extents.x, y.Center.x, y.Extents.x),
                overlap(x.Center.y, x.Extents.y, y.Center.y, y.Extents.y),
                overlap(x.Center.z, x.Extents.z, y.Center.z, y.Extents.z)};
            std::sort(widths.begin(), widths.end());
            if (widths[0] < -1e-5 || widths[1] <= 0.0)
            {
                return 0.0;
            }
            return widths[1] * widths[2];
        }

        double ContactConductance(const MatterBody& a, const MatterBody& b, double area)
        {
            const double kA = Conductivity(a);
            const double kB = Conductivity(b);
            if (kA <= 0.0 || kB <= 0.0)
            {
                return 0.0;
            }
            const double resistance = std::cbrt(a.Sample.VolumeM3) / (2.0 * kA) +
                std::cbrt(b.Sample.VolumeM3) / (2.0 * kB);
            return resistance > 0.0 ? area / resistance : 0.0;
        }

        double SpeciesMass(const MatterBody& body, std::size_t index)
        {
            return index < body.Sample.Species.size() ? body.Sample.Species[index].MassKg : 0.0;
        }

        void TransferSpecies(MatterBody& source, MatterBody& sink, const SubstanceDefinition& definition,
                             MatterState phase, double mass)
        {
            if (!EnsureConstituent(sink, definition, phase))
            {
                return;
            }
            const auto sourceIndex = FindConstituent(source, definition);
            const auto sinkIndex = FindConstituent(sink, definition);
            const auto& curve = source.Constituents[sourceIndex].Curve;
            const auto interval = std::find_if(curve.Intervals.begin(), curve.Intervals.begin() + curve.Count,
                [&](const PhaseInterval& item) { return item.Phase == phase; });
            const double energy = std::clamp(mass * SpecificEnthalpy(*interval, source.Sample.TemperatureK),
                0.0, source.Sample.EnthalpyJ);
            source.Sample.Species[sourceIndex].MassKg -= mass;
            sink.Sample.Species[sinkIndex].MassKg += mass;
            source.Sample.EnthalpyJ -= energy;
            sink.Sample.EnthalpyJ += energy;
        }

        void Diffuse(MatterBody& a, MatterBody& b, double area)
        {
            const auto isSinglePhase = [](const MatterBody& body, MatterState phase) {
                return body.Sample.PhaseMassKg[static_cast<std::size_t>(phase)] >= body.Sample.MassKg * (1.0 - 1e-10);
            };
            MatterState phase = MatterState::Gas;
            if (!isSinglePhase(a, phase) || !isSinglePhase(b, phase))
            {
                phase = MatterState::Liquid;
                if (!isSinglePhase(a, phase) || !isSinglePhase(b, phase))
                {
                    return;
                }
            }
            const double fallback = phase == MatterState::Gas ? 2e-5 : 0.0;
            const auto diffusivity = [fallback](const MatterBody& body) {
                return body.Settings.DiffusivityM2PerS < 0.0 ? fallback : body.Settings.DiffusivityM2PerS;
            };
            const double da = diffusivity(a);
            const double db = diffusivity(b);
            if (da <= 0.0 || db <= 0.0)
            {
                return;
            }
            const double va = a.Sample.VolumeM3;
            const double vb = b.Sample.VolumeM3;
            if (va <= 0.0 || vb <= 0.0)
            {
                return;
            }
            const double resistance = 0.5 * (std::cbrt(va) / da + std::cbrt(vb) / db);
            // Limit the explicit exchange so no species can overshoot equal concentration.
            const double coefficient = (std::min)(area * StepSeconds / resistance, 0.25 * (std::min)(va, vb));
            if (coefficient <= 0.0)
            {
                return;
            }
            const std::size_t aCount = a.Constituents.size();
            const std::size_t bCount = b.Constituents.size();
            bool changed = false;
            const auto exchange = [&](const SubstanceDefinition& definition, std::size_t ia, std::size_t ib) {
                const double gradient = SpeciesMass(a, ia) / va - SpeciesMass(b, ib) / vb;
                if (gradient > 0.0)
                {
                    TransferSpecies(a, b, definition, phase, gradient * coefficient);
                    changed = true;
                }
                else if (gradient < 0.0)
                {
                    TransferSpecies(b, a, definition, phase, -gradient * coefficient);
                    changed = true;
                }
            };
            for (std::size_t index = 0; index < aCount; ++index)
            {
                const auto& definition = *a.Constituents[index].Definition;
                exchange(definition, index, FindConstituent(b, definition));
            }
            for (std::size_t index = 0; index < bCount; ++index)
            {
                const auto& definition = *b.Constituents[index].Definition;
                const auto ia = FindConstituent(a, definition);
                if (ia >= aCount)
                {
                    exchange(definition, ia, index);
                }
            }
            if (changed)
            {
                Evaluate(a);
                Evaluate(b);
            }
        }

        double AvailableTermMass(const MatterBody& body, const ReactionTerm& term)
        {
            const auto index = FindConstituent(body, *term.Species);
            return index < body.Sample.Species.size() ?
                body.Sample.Species[index].PhaseMassKg[static_cast<std::size_t>(term.Phase)] : 0.0;
        }

        double TermEnthalpy(const MatterBody& body, const ReactionTerm& term, double temperatureK)
        {
            const auto index = FindConstituent(body, *term.Species);
            const auto& curve = body.Constituents[index].Curve;
            const auto interval = std::find_if(curve.Intervals.begin(), curve.Intervals.begin() + curve.Count,
                [&](const PhaseInterval& item) { return item.Phase == term.Phase; });
            return SpecificEnthalpy(*interval, temperatureK);
        }

        struct ReactionInput
        {
            const ReactionTerm* Term;
            MatterBody* Body;
            double EnergyPerKg;
        };

        void ApplyReaction(MatterBody& a, MatterBody* b, const MatterReaction& reaction, bool reverse,
                           double contactArea, MatterBalance& ledger)
        {
            double temperatureK = b ? (a.Sample.TemperatureK + b->Sample.TemperatureK) * 0.5 : a.Sample.TemperatureK;
            const double pressurePa = b ? (a.Sample.PressurePa + b->Sample.PressurePa) * 0.5 : a.Sample.PressurePa;
            if (pressurePa < reaction.MinimumPressurePa)
            {
                return;
            }
            if (reaction.Catalyst.Species && AvailableTermMass(a, reaction.Catalyst) +
                (b ? AvailableTermMass(*b, reaction.Catalyst) : 0.0) <= 0.0)
            {
                return;
            }
            const auto& reactants = reverse ? reaction.Products : reaction.Reactants;
            const auto& products = reverse ? reaction.Reactants : reaction.Products;
            const ArrheniusRate& kinetics = reverse ? reaction.Reverse : reaction.Forward;
            const double smallerVolume = b ? (std::min)(a.Sample.VolumeM3, b->Sample.VolumeM3) : a.Sample.VolumeM3;
            const double reactingVolume = b ? (std::min)(smallerVolume, contactArea * std::cbrt(smallerVolume)) : smallerVolume;
            if (reactingVolume <= 0.0 || kinetics.PreExponential <= 0.0)
            {
                return;
            }

            std::vector<ReactionInput> inputs;
            double extentLimit = std::numeric_limits<double>::infinity();
            double logConcentration = 0.0;
            double consumedMassPerMole = 0.0;
            constexpr double ReferenceTemperatureK = 298.15;
            double referenceEnthalpyChange = 0.0;
            bool usesA = false;
            bool usesB = false;
            bool foundSurface = false;
            for (const auto& term : reactants)
            {
                const double amountA = AvailableTermMass(a, term);
                const double amountB = b ? AvailableTermMass(*b, term) : 0.0;
                const double mass = (std::max)(amountA, amountB);
                if (mass <= 0.0)
                {
                    return;
                }
                MatterBody& donor = amountB > amountA ? *b : a;
                usesA |= &donor == &a;
                usesB |= &donor == b;
                if (!foundSurface && term.Phase != MatterState::Gas)
                {
                    temperatureK = donor.Sample.TemperatureK;
                    foundSurface = true;
                }
                const double energyPerKg = (std::max)(0.0, TermEnthalpy(donor, term, donor.Sample.TemperatureK));
                const double kilogramsPerMole = term.Coefficient * term.Species->MolarMassKg;
                consumedMassPerMole += kilogramsPerMole;
                referenceEnthalpyChange -= kilogramsPerMole * TermEnthalpy(donor, term, ReferenceTemperatureK);
                extentLimit = (std::min)(extentLimit, 0.25 * mass / kilogramsPerMole);
                const double concentration = mass / (term.Species->MolarMassKg * donor.Sample.VolumeM3);
                logConcentration += term.Order * std::log(concentration);
                inputs.push_back({&term, &donor, energyPerKg});
            }
            if ((b && !(usesA && usesB)) || temperatureK < (std::max)(1.0, reaction.MinimumTemperatureK))
            {
                return;
            }
            // Rate data uses mol/m³ for concentration and mol/(m³ s) for the rate of progress.
            const double rate = kinetics.Evaluate(temperatureK) *
                std::exp(std::clamp(logConcentration + reaction.PressureExponent * std::log(pressurePa / StandardPressurePa),
                    -700.0, 700.0));
            const double rateExtent = rate * reactingVolume * StepSeconds;
            if (!(rateExtent > 0.0))
            {
                return;
            }

            std::vector<MatterBody*> destinations;
            double productMassPerMole = 0.0;
            for (const auto& term : products)
            {
                const auto phase = static_cast<std::size_t>(term.Phase);
                MatterBody* destination = inputs.front().Body;
                if (b && a.Sample.PhaseMassKg[phase] != b->Sample.PhaseMassKg[phase])
                {
                    destination = a.Sample.PhaseMassKg[phase] > b->Sample.PhaseMassKg[phase] ? &a : b;
                }
                if (!EnsureConstituent(*destination, *term.Species, term.Phase))
                {
                    return;
                }
                destinations.push_back(destination);
                const double kilogramsPerMole = term.Coefficient * term.Species->MolarMassKg;
                productMassPerMole += kilogramsPerMole;
                referenceEnthalpyChange += kilogramsPerMole * TermEnthalpy(*destination, term, ReferenceTemperatureK);
            }
            const double reactionHeat = (reverse ? -reaction.HeatJPerMole : reaction.HeatJPerMole) + referenceEnthalpyChange;
            const double totalEnergy = a.Sample.EnthalpyJ + (b ? b->Sample.EnthalpyJ : 0.0);
            if (reactionHeat < 0.0)
            {
                extentLimit = (std::min)(extentLimit, 0.25 * totalEnergy / -reactionHeat);
            }
            const double extent = (std::min)(rateExtent, extentLimit);
            if (!(extent > 0.0))
            {
                return;
            }
            ledger.ReactionSourceJ += reactionHeat * extent;
            double productEnergy = reactionHeat * extent;
            for (const auto& input : inputs)
            {
                const auto& term = *input.Term;
                auto& donor = *input.Body;
                const double mass = extent * term.Coefficient * term.Species->MolarMassKg;
                const auto index = FindConstituent(donor, *term.Species);
                donor.Sample.Species[index].MassKg -= mass;
                const double sensible = (std::min)(mass * input.EnergyPerKg, donor.Sample.EnthalpyJ);
                donor.Sample.EnthalpyJ -= sensible;
                productEnergy += sensible;
            }
            if (productEnergy < 0.0)
            {
                // Draw remaining endothermic demand from the participants' sensible enthalpy.
                const double remaining = a.Sample.EnthalpyJ + (b ? b->Sample.EnthalpyJ : 0.0);
                const double energyScale = std::clamp(1.0 + productEnergy / remaining, 0.0, 1.0);
                a.Sample.EnthalpyJ *= energyScale;
                if (b)
                {
                    b->Sample.EnthalpyJ *= energyScale;
                }
                productEnergy = 0.0;
            }
            for (std::size_t index = 0; index < products.size(); ++index)
            {
                const auto& term = products[index];
                auto& destination = *destinations[index];
                const double fraction = term.Coefficient * term.Species->MolarMassKg / productMassPerMole;
                const auto species = FindConstituent(destination, *term.Species);
                destination.Sample.Species[species].MassKg += extent * consumedMassPerMole * fraction;
                destination.Sample.EnthalpyJ += productEnergy * fraction;
            }
            a.Sample.ReactionRateMolPerS += extent / StepSeconds;
            Evaluate(a);
            if (b)
            {
                b->Sample.ReactionRateMolPerS += extent / StepSeconds;
                Evaluate(*b);
            }
        }

        void React(MatterBody& a, MatterBody* b, double contactArea, MatterBalance& ledger)
        {
            if (!a.Settings.Chemistry || (b && !b->Settings.Chemistry))
            {
                return;
            }
            for (const auto& reaction : MatterReactions())
            {
                ApplyReaction(a, b, reaction, false, contactArea, ledger);
                if (reaction.Reverse.PreExponential > 0.0)
                {
                    ApplyReaction(a, b, reaction, true, contactArea, ledger);
                }
            }
        }

        // ---------------------------------------------------------------- Environment

        // An environment is a gas mixture. Without an explicit composition it is dry air with the configured
        // oxygen mole fraction, plus water vapor at the configured relative humidity over liquid water.
        MatterSettings EnvironmentMatter(const MatterSettings& settings, double volumeM3)
        {
            MatterSettings result = settings;
            result.InitialState = MatterState::Gas;
            // Each species stays a gas. Condensation onto bodies is a mass transfer, not a phase change of the air.
            result.PhaseTransition = false;
            result.Substance = "Air";
            result.MassKg = 0.0;
            result.VolumeM3 = settings.VolumeM3 > 0.0 ? settings.VolumeM3 : volumeM3;
            if (!settings.Composition.empty())
            {
                for (auto& fraction : result.Composition)
                {
                    fraction.PhaseOverride = -1;
                }
                return result;
            }
            result.Composition = HumidAirComposition(settings.TemperatureK, settings.PressurePa,
                settings.RelativeHumidity, settings.OxygenMoleFraction);
            return result;
        }

        bool InitializeEnvironment(MatterBody& body, const MatterSettings& settings, const DirectX::BoundingBox& bounds,
                                   bool reservoir)
        {
            const double volume = reservoir ? SceneEnvironmentVolumeM3 :
                8.0 * bounds.Extents.x * bounds.Extents.y * bounds.Extents.z;
            if (!InitializeBody(body, EnvironmentMatter(settings, volume), bounds))
            {
                return false;
            }
            body.Environment = true;
            body.Reservoir = reservoir;
            body.ReservoirSample = body.Sample;
            return true;
        }

        // The scene environment returns to its configured state. Species that bodies added keep zero mass.
        void ResetReservoir(MatterBody& body)
        {
            body.Sample = body.ReservoirSample;
            for (std::size_t index = body.Sample.Species.size(); index < body.Constituents.size(); ++index)
            {
                body.Sample.Species.push_back({body.Constituents[index].Definition->Id});
            }
        }

        MatterBody& EnvironmentOf(const MatterBody& body, MatterBody& global, const std::vector<MatterBody*>& local)
        {
            const auto center = DirectX::XMLoadFloat3(&body.Bounds.Center);
            for (MatterBody* region : local)
            {
                if (region->Bounds.Contains(center) != DirectX::DISJOINT)
                {
                    return *region;
                }
            }
            return global;
        }

        double SurfaceArea(const MatterBody& body)
        {
            const auto& extents = body.Bounds.Extents;
            return 8.0 * (extents.x * extents.y + extents.x * extents.z + extents.y * extents.z);
        }

        double ReducedCapacity(const MatterBody& a, const MatterBody& b)
        {
            const double capacityA = Capacity(a);
            const double capacityB = Capacity(b);
            return capacityA > 0.0 && capacityB > 0.0 ? 1.0 / (1.0 / capacityA + 1.0 / capacityB) : 0.0;
        }

        const PhaseInterval* FindInterval(const Constituent& constituent, MatterState phase)
        {
            return Science::FindInterval(constituent.Curve, phase);
        }

        // Moves condensed mass to the environment as vapor, or vapor onto the body as condensate.
        // The flux follows the vapor density difference between the saturated surface and the surrounding gas.
        // The mass transfer coefficient comes from the convective coefficient by the Lewis analogy (Le = 1).
        bool ExchangeVapor(MatterBody& body, MatterBody& environment, double area)
        {
            if (!body.Settings.PhaseTransition || body.Settings.InitialState == MatterState::Gas)
            {
                return false;
            }
            const double environmentHeat = environment.Sample.MassKg > 0.0 ? Capacity(environment) / environment.Sample.MassKg : 0.0;
            const double environmentDensity = environment.Sample.DensityKgM3;
            const double environmentVolume = environment.Sample.VolumeM3;
            if (environmentHeat <= 0.0 || environmentDensity <= 0.0 || environmentVolume <= 0.0)
            {
                return false;
            }
            const double transferVelocity = body.Settings.ConvectionWPerM2K / (environmentDensity * environmentHeat);
            const double bodyK = body.Sample.TemperatureK;
            constexpr auto Gas = static_cast<std::size_t>(MatterState::Gas);

            const auto exchange = [&](const SubstanceDefinition& definition) {
                const double saturationPa = (std::min)(SaturationPressure(definition, bodyK), body.Sample.PressurePa);
                if (saturationPa <= 0.0)
                {
                    return false;
                }
                const double surfaceDensity = saturationPa * definition.MolarMassKg / (GasConstant * bodyK);
                std::size_t environmentIndex = FindConstituent(environment, definition);
                const double vaporMass = SpeciesMass(environment, environmentIndex) > 0.0 ?
                    environment.Sample.Species[environmentIndex].PhaseMassKg[Gas] : 0.0;
                const double vaporDensity = vaporMass / environmentVolume;
                const double flux = transferVelocity * area * (surfaceDensity - vaporDensity) * StepSeconds;
                if (flux > 0.0)
                {
                    const auto bodyIndex = FindConstituent(body, definition);
                    if (bodyIndex >= body.Constituents.size())
                    {
                        return false;
                    }
                    const auto& phases = body.Sample.Species[bodyIndex].PhaseMassKg;
                    double mass = (std::min)(flux, phases[0] + phases[1]);
                    if (!environment.Reservoir)
                    {
                        // Do not overshoot saturation of a bounded environment in one step.
                        mass = (std::min)(mass, 0.5 * (surfaceDensity - vaporDensity) * environmentVolume);
                    }
                    const PhaseInterval* vapor = FindInterval(body.Constituents[bodyIndex], MatterState::Gas);
                    if (!(mass > 0.0) || !vapor || !EnsureConstituent(environment, definition, MatterState::Gas))
                    {
                        return false;
                    }
                    environmentIndex = FindConstituent(environment, definition);
                    // The vapor leaves with its enthalpy at the surface temperature, so the latent heat cools the body.
                    const double energy = std::clamp(mass * SpecificEnthalpy(*vapor, bodyK), 0.0, body.Sample.EnthalpyJ);
                    body.Sample.Species[bodyIndex].MassKg -= mass;
                    body.Sample.EnthalpyJ -= energy;
                    environment.Sample.Species[environmentIndex].MassKg += mass;
                    environment.Sample.EnthalpyJ += energy;
                    return true;
                }
                if (flux < 0.0 && vaporMass > 0.0)
                {
                    double mass = (std::min)(-flux, 0.5 * vaporMass);
                    if (!environment.Reservoir)
                    {
                        mass = (std::min)(mass, 0.5 * (vaporDensity - surfaceDensity) * environmentVolume);
                    }
                    const PhaseInterval* vapor = FindInterval(environment.Constituents[environmentIndex], MatterState::Gas);
                    const bool accepted = EnsureConstituent(body, definition, MatterState::Liquid) ||
                        EnsureConstituent(body, definition, MatterState::Solid);
                    if (!(mass > 0.0) || !vapor || !accepted)
                    {
                        return false;
                    }
                    const auto bodyIndex = FindConstituent(body, definition);
                    // The condensate arrives with the vapor enthalpy, so the latent heat warms the body.
                    const double energy = std::clamp(mass * SpecificEnthalpy(*vapor, environment.Sample.TemperatureK),
                        0.0, environment.Sample.EnthalpyJ);
                    environment.Sample.Species[environmentIndex].MassKg -= mass;
                    environment.Sample.EnthalpyJ -= energy;
                    body.Sample.Species[bodyIndex].MassKg += mass;
                    body.Sample.EnthalpyJ += energy;
                    return true;
                }
                return false;
            };

            bool changed = false;
            const std::size_t bodyCount = body.Constituents.size();
            for (std::size_t index = 0; index < bodyCount; ++index)
            {
                changed |= exchange(*body.Constituents[index].Definition);
            }
            for (std::size_t index = 0; index < environment.Constituents.size(); ++index)
            {
                const auto& definition = *environment.Constituents[index].Definition;
                if (FindConstituent(body, definition) >= bodyCount)
                {
                    changed |= exchange(definition);
                }
            }
            return changed;
        }

        // A solid or liquid body does not hold gas. Gas from boiling, sublimation or reactions rises into the
        // surrounding environment with its enthalpy.
        bool VentGas(MatterBody& body, MatterBody& environment)
        {
            if (body.Settings.InitialState == MatterState::Gas)
            {
                return false;
            }
            constexpr auto Gas = static_cast<std::size_t>(MatterState::Gas);
            bool changed = false;
            for (std::size_t index = 0; index < body.Constituents.size(); ++index)
            {
                const double mass = body.Sample.Species[index].PhaseMassKg[Gas];
                const auto& definition = *body.Constituents[index].Definition;
                const PhaseInterval* vapor = FindInterval(body.Constituents[index], MatterState::Gas);
                if (!(mass > 0.0) || !vapor || !EnsureConstituent(environment, definition, MatterState::Gas))
                {
                    continue;
                }
                const auto environmentIndex = FindConstituent(environment, definition);
                const double energy = std::clamp(mass * SpecificEnthalpy(*vapor, body.Sample.TemperatureK),
                    0.0, body.Sample.EnthalpyJ);
                body.Sample.Species[index].MassKg -= mass;
                body.Sample.EnthalpyJ -= energy;
                environment.Sample.Species[environmentIndex].MassKg += mass;
                environment.Sample.EnthalpyJ += energy;
                changed = true;
            }
            return changed;
        }

        void ExchangeHeatWithEnvironment(MatterBody& body, MatterBody& environment, double area, MatterBalance& ledger)
        {
            auto& sample = body.Sample;
            const double before = sample.EnthalpyJ;
            const double ambientK = environment.Sample.TemperatureK;
            const double deltaK = ambientK - sample.TemperatureK;

            // Heating, absorbed sunlight and thermal radiation cross the boundary of the simulated system.
            // The surrounding gas is treated as transparent, so radiation exchanges with surfaces at its temperature.
            const double radiation = sample.Emissivity * StefanBoltzmann * area *
                (std::pow(ambientK, 4) - std::pow(sample.TemperatureK, 4));
            const double maximumRadiation = std::abs(deltaK) * Capacity(body) / StepSeconds;
            const double externalW = body.Settings.HeatingW +
                area * 0.25 * sample.Emissivity * environment.Settings.SolarWPerM2 +
                std::clamp(radiation, -maximumRadiation, maximumRadiation);
            sample.EnthalpyJ = (std::max)(0.0, before + StepSeconds * externalW);
            ledger.ExternalHeatJ += sample.EnthalpyJ - before;

            // Convection exchanges heat with the gas around the body, which warms or cools in return.
            const double maximumConvection = std::abs(deltaK) * ReducedCapacity(body, environment);
            const double convection = std::clamp(body.Settings.ConvectionWPerM2K * area * deltaK * StepSeconds,
                -maximumConvection, maximumConvection);
            sample.EnthalpyJ += convection;
            environment.Sample.EnthalpyJ -= convection;
            sample.HeatFlowW = (sample.EnthalpyJ - before) / StepSeconds;
            Evaluate(body);
            Evaluate(environment);
        }

        // ---------------------------------------------------------------- Shared gas field

        struct GasVolumeEntry
        {
            Registry::EntityRef Owner;
            MatterSettings Settings;
            DirectX::BoundingBox Bounds;

            bool operator==(const GasVolumeEntry& other) const
            {
                const auto same = [](const DirectX::XMFLOAT3& a, const DirectX::XMFLOAT3& b) {
                    return a.x == b.x && a.y == b.y && a.z == b.z;
                };
                return Owner.Id == other.Owner.Id && Owner.Generation == other.Owner.Generation &&
                    Settings == other.Settings && same(Bounds.Center, other.Bounds.Center) &&
                    same(Bounds.Extents, other.Bounds.Extents);
            }
        };

        struct CachedGasSample
        {
            Registry::EntityRef Owner;
            MatterSample Sample;
        };

        struct SceneGas
        {
            GasField Field;
            std::vector<GasVolumeEntry> Volumes;
            // Gas-only constituents for each field species. Bodies inside the field exchange with a copy of it.
            MatterBody Prototype;
            std::vector<std::size_t> PrototypeIndex; // Field species -> prototype constituent.
            std::unordered_map<EntityID, CachedGasSample> Samples;
            double BudgetMilliseconds = 8.0;
            double FrameMilliseconds = 0.0; // Spent in the current frame.
        };
        SceneGas sceneGas;

        bool HasGasData(const SubstanceDefinition& definition)
        {
            return definition.MolarMassKg > 0.0 &&
                definition.Phases[static_cast<std::size_t>(MatterState::Gas)].SpecificHeatJPerKgK > 0.0;
        }

        // Gas-phase mass fractions an entity puts into the field.
        std::vector<SpeciesFraction> GasComposition(const MatterSettings& settings)
        {
            if (!settings.Composition.empty())
            {
                return settings.Composition;
            }
            const auto* preset = SubstanceDatabase::FindMatterPreset(settings.Substance);
            if (settings.Substance == "Air")
            {
                return HumidAirComposition(settings.TemperatureK, settings.PressurePa, settings.RelativeHumidity,
                    settings.OxygenMoleFraction);
            }
            if (preset && !preset->Composition.empty())
            {
                return preset->Composition;
            }
            return {{settings.Substance, 1.0, -1}};
        }

        DirectX::BoundingBox VolumeDomain(const GasVolumeEntry& volume)
        {
            const auto& gas = volume.Settings.GasVolume;
            const bool expands = gas.Mode == GasVolumeMode::Initial || gas.Mode == GasVolumeMode::Emitter;
            const float scale = expands ? static_cast<float>(std::clamp(gas.DomainScale, 1.0, 16.0)) : 1.0f;
            DirectX::BoundingBox domain = volume.Bounds;
            domain.Extents = {domain.Extents.x * scale, domain.Extents.y * scale, domain.Extents.z * scale};
            return domain;
        }

        GasFieldEnvironment FieldEnvironment(const MatterBody& environment, const std::vector<GasFieldSpecies>& species)
        {
            GasFieldEnvironment result;
            result.MoleFractions.assign(species.size(), 0.0);
            for (std::size_t s = 0; s < species.size(); ++s)
            {
                const auto index = FindConstituent(environment, *species[s].Definition);
                if (index < environment.Sample.Species.size())
                {
                    result.MoleFractions[s] = environment.Sample.Species[index].MassKg / species[s].Definition->MolarMassKg;
                }
            }
            const auto& settings = environment.Settings;
            result.TemperatureK = environment.Sample.TemperatureK;
            result.PressurePa = environment.Sample.PressurePa;
            result.ReferenceHeightM = environment.Reservoir ? 0.0 : environment.Bounds.Center.y;
            result.LapseRateKPerM = std::clamp(settings.LapseRateKPerKm, -50.0, 50.0) / 1000.0;
            result.GravityMPerS2 = settings.GravityMPerS2;
            result.WindMPerS = settings.WindMPerS;
            return result;
        }

        bool Inside(const DirectX::BoundingBox& box, const DirectX::XMFLOAT3& point)
        {
            return box.Contains(DirectX::XMLoadFloat3(&point)) != DirectX::DISJOINT;
        }

        // Builds the field from the gas volumes. The environment around the field fills the cells outside them.
        bool BuildSceneGas(const std::vector<GasVolumeEntry>& volumes, MatterBody& global,
                           const std::vector<MatterBody*>& local, const std::vector<MatterBody*>& sorted)
        {
            sceneGas.Field.Clear();
            sceneGas.Samples.clear();
            if (volumes.empty())
            {
                return false;
            }
            GasFieldDescription description;
            DirectX::BoundingBox domain = VolumeDomain(volumes.front());
            bool open = false;
            int resolution = 8;
            double budget = 0.5;
            for (const auto& volume : volumes)
            {
                DirectX::BoundingBox::CreateMerged(domain, domain, VolumeDomain(volume));
                const auto& gas = volume.Settings.GasVolume;
                open |= gas.Mode != GasVolumeMode::Bounded && gas.OpenBoundary;
                resolution = (std::max)(resolution, gas.Resolution);
                budget = (std::max)(budget, gas.BudgetMilliseconds);
            }
            const auto& first = volumes.front().Settings;
            description.Domain = domain;
            description.Resolution = resolution;
            description.OpenBoundary = open;
            description.ParticleRadiusM = first.GasVolume.ParticleRadiusM;
            description.DiffusivityM2PerS = first.DiffusivityM2PerS > 0.0 ? first.DiffusivityM2PerS : 2e-5;
            sceneGas.BudgetMilliseconds = budget;

            // Species: the surrounding environment, the gas volumes, gas-capable species of bodies inside, and
            // gaseous reaction products, so every exchange inside the field has a place to go.
            const auto addSpecies = [&](const SubstanceDefinition* definition) {
                if (definition && HasGasData(*definition) &&
                    std::find(description.Species.begin(), description.Species.end(), definition) == description.Species.end())
                {
                    description.Species.push_back(definition);
                }
            };
            MatterBody probe;
            probe.Bounds = domain;
            const MatterBody& environment = EnvironmentOf(probe, global, local);
            for (const auto& constituent : environment.Constituents)
            {
                addSpecies(constituent.Definition);
            }
            for (const auto& volume : volumes)
            {
                for (const auto& fraction : GasComposition(volume.Settings))
                {
                    addSpecies(SubstanceDatabase::FindMatterPreset(fraction.Id));
                }
            }
            for (const MatterBody* body : sorted)
            {
                if (Inside(domain, body->Bounds.Center))
                {
                    for (const auto& constituent : body->Constituents)
                    {
                        addSpecies(constituent.Definition);
                    }
                }
            }
            for (const auto& reaction : MatterReactions())
            {
                for (const auto& term : reaction.Products)
                {
                    if (term.Phase == MatterState::Gas)
                    {
                        addSpecies(term.Species);
                    }
                }
            }

            std::vector<GasFieldSpecies> speciesInfo;
            for (const auto* definition : description.Species)
            {
                speciesInfo.push_back({definition});
            }
            description.Environment = FieldEnvironment(environment, speciesInfo);
            for (const auto& volume : volumes)
            {
                GasFieldSource source;
                source.Bounds = volume.Bounds;
                source.TemperatureK = std::clamp(volume.Settings.TemperatureK, 1.0, 30000.0);
                source.MassFractions.assign(description.Species.size(), 0.0);
                for (const auto& fraction : GasComposition(volume.Settings))
                {
                    const auto* definition = SubstanceDatabase::FindMatterPreset(fraction.Id);
                    const auto found = std::find(description.Species.begin(), description.Species.end(), definition);
                    if (found != description.Species.end() && fraction.MassFraction > 0.0)
                    {
                        source.MassFractions[found - description.Species.begin()] += fraction.MassFraction;
                    }
                }
                if (volume.Settings.GasVolume.Mode == GasVolumeMode::Emitter)
                {
                    source.EmissionKgPerS = (std::max)(0.0, volume.Settings.GasVolume.EmissionKgPerS);
                }
                description.Sources.push_back(source);
            }
            if (!sceneGas.Field.Build(description))
            {
                return false;
            }

            // The prototype holds each field species as gas, with the same enthalpy lines as the field.
            auto& prototype = sceneGas.Prototype;
            prototype = {};
            prototype.Settings = EnvironmentMatter(environment.Settings, 1.0);
            prototype.Environment = true;
            prototype.Sample.PressurePa = environment.Sample.PressurePa;
            sceneGas.PrototypeIndex.clear();
            for (const auto& species : sceneGas.Field.Species())
            {
                if (!EnsureConstituent(prototype, *species.Definition, MatterState::Gas))
                {
                    sceneGas.Field.Clear();
                    return false;
                }
                sceneGas.PrototypeIndex.push_back(FindConstituent(prototype, *species.Definition));
            }
            return true;
        }

        // A body inside the field exchanges with the gas of the cells around it, as with any environment.
        void ExchangeWithField(MatterBody& body, double area, MatterBalance& ledger)
        {
            auto& field = sceneGas.Field;
            const GasFieldPatch patch = field.Gather(body.Bounds);
            MatterBody environment = sceneGas.Prototype;
            environment.Bounds = body.Bounds;
            const auto& species = field.Species();
            for (std::size_t s = 0; s < species.size(); ++s)
            {
                environment.Sample.Species[sceneGas.PrototypeIndex[s]].MassKg = patch.SpeciesMassKg[s];
            }
            environment.Sample.PressurePa = patch.PressurePa;
            environment.Sample.EnthalpyJ = patch.EnthalpyJ;
            if (!(patch.EnthalpyJ > 0.0))
            {
                return;
            }
            Evaluate(environment);
            const double enthalpyBefore = environment.Sample.EnthalpyJ;

            if (body.Settings.Thermal)
            {
                ExchangeHeatWithEnvironment(body, environment, area, ledger);
            }
            if (body.Settings.Interaction)
            {
                bool changed = ExchangeVapor(body, environment, area);
                changed |= VentGas(body, environment);
                if (changed)
                {
                    Evaluate(body);
                    Evaluate(environment);
                }
                Diffuse(body, environment, area);
                React(body, &environment, area, ledger);
            }

            std::vector<double> delta(species.size(), 0.0);
            for (std::size_t s = 0; s < species.size(); ++s)
            {
                delta[s] = environment.Sample.Species[sceneGas.PrototypeIndex[s]].MassKg - patch.SpeciesMassKg[s];
            }
            // Every gas a body can release is a field species, so no constituent beyond the prototype gains mass.
            ledger.ExternalHeatJ += field.Scatter(patch, delta, environment.Sample.EnthalpyJ - enthalpyBefore);
        }

        void AdvanceSceneGas(MatterBody& global, const std::vector<MatterBody*>& local, MatterBalance& ledger)
        {
            auto& field = sceneGas.Field;
            MatterBody probe;
            probe.Bounds = field.Domain();
            MatterBody& environment = EnvironmentOf(probe, global, local);
            const auto& species = field.Species();
            const GasFieldDiagnostics before = field.Diagnostics();
            std::vector<double> boundaryKg(species.size(), 0.0);
            double boundaryJ = 0.0;
            const double budget = (std::max)(0.0, sceneGas.BudgetMilliseconds - sceneGas.FrameMilliseconds);
            const auto start = std::chrono::steady_clock::now();
            field.Advance(StepSeconds, budget, FieldEnvironment(environment, species), boundaryKg, boundaryJ);
            sceneGas.FrameMilliseconds +=
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();

            // Gas that left the field joins the environment around it, and gas that entered leaves it.
            for (std::size_t s = 0; s < species.size(); ++s)
            {
                if (boundaryKg[s] == 0.0 || !EnsureConstituent(environment, *species[s].Definition, MatterState::Gas))
                {
                    continue;
                }
                auto& mass = environment.Sample.Species[FindConstituent(environment, *species[s].Definition)].MassKg;
                mass = (std::max)(0.0, mass + boundaryKg[s]);
            }
            environment.Sample.EnthalpyJ = (std::max)(0.0, environment.Sample.EnthalpyJ + boundaryJ);
            Evaluate(environment);

            const GasFieldDiagnostics& after = field.Diagnostics();
            ledger.ExternalMassKg += (after.SourceMassKg - before.SourceMassKg) -
                (after.PrecipitationMassKg - before.PrecipitationMassKg);
            // The field counts potential energy; the environment receives enthalpy only.
            ledger.ExternalHeatJ += (after.SourceEnergyJ - before.SourceEnergyJ) -
                (after.PrecipitationEnergyJ - before.PrecipitationEnergyJ) +
                (after.BoundaryEnergyJ - before.BoundaryEnergyJ) + boundaryJ;
        }

        // Inspector state of a gas volume: the cells inside its bounds.
        MatterSample GasVolumeSample(const DirectX::BoundingBox& bounds)
        {
            const auto& field = sceneGas.Field;
            const GasFieldPatch patch = field.Gather(bounds);
            MatterSample sample;
            sample.TemperatureK = patch.TemperatureK;
            sample.PressurePa = patch.PressurePa;
            sample.VolumeM3 = patch.VolumeM3;
            sample.EnthalpyJ = patch.EnthalpyJ;
            const auto& species = field.Species();
            for (std::size_t s = 0; s < species.size(); ++s)
            {
                const auto& definition = *species[s].Definition;
                MatterSpeciesSample entry{definition.Id};
                const double condensate = patch.CondensateMassKg[s];
                const auto condensedPhase = patch.TemperatureK >= definition.MeltingK ? MatterState::Liquid : MatterState::Solid;
                entry.PhaseMassKg[static_cast<std::size_t>(MatterState::Gas)] = patch.SpeciesMassKg[s];
                entry.PhaseMassKg[static_cast<std::size_t>(condensedPhase)] = condensate;
                entry.MassKg = patch.SpeciesMassKg[s] + condensate;
                for (std::size_t phase = 0; phase < 3; ++phase)
                {
                    sample.PhaseMassKg[phase] += entry.PhaseMassKg[phase];
                }
                sample.MassKg += entry.MassKg;
                if (entry.MassKg > 0.0)
                {
                    sample.Species.push_back(entry);
                }
            }
            sample.DensityKgM3 = sample.VolumeM3 > 0.0 ? sample.MassKg / sample.VolumeM3 : 0.0;
            return sample;
        }

        void Step(std::vector<MatterBody*>& sorted, MatterBody& global, const std::vector<MatterBody*>& local)
        {
            ResetReservoir(global);
            balance = {};
            // The environments are part of the balance, so exchanges with them leave no residual.
            const auto accumulate = [&](double sign) {
                const auto add = [&](const MatterBody& body) {
                    balance.MassResidualKg += sign * body.Sample.MassKg;
                    balance.EnthalpyResidualJ += sign * body.Sample.EnthalpyJ;
                };
                for (const MatterBody* body : sorted)
                {
                    add(*body);
                }
                for (const MatterBody* body : local)
                {
                    add(*body);
                }
                add(global);
                if (sceneGas.Field.Valid())
                {
                    // The field's energy includes gravitational potential energy; its changes are listed as external.
                    sceneGas.Field.RefreshDiagnostics();
                    balance.MassResidualKg += sign * sceneGas.Field.Diagnostics().MassKg;
                    balance.EnthalpyResidualJ += sign * sceneGas.Field.Diagnostics().EnergyJ;
                }
            };
            accumulate(-1.0);
            if (sceneGas.Field.Valid())
            {
                AdvanceSceneGas(global, local, balance);
            }
            for (MatterBody* body : sorted)
            {
                auto& sample = body->Sample;
                sample.HeatFlowW = 0.0;
                sample.ReactionRateMolPerS = 0.0;
                const double area = SurfaceArea(*body);
                if (sceneGas.Field.Valid() && Inside(sceneGas.Field.Domain(), body->Bounds.Center))
                {
                    React(*body, nullptr, 0.0, balance);
                    ExchangeWithField(*body, area, balance);
                    continue;
                }
                MatterBody& environment = EnvironmentOf(*body, global, local);
                if (body->Settings.Thermal)
                {
                    ExchangeHeatWithEnvironment(*body, environment, area, balance);
                }
                React(*body, nullptr, 0.0, balance);
                if (!body->Settings.Interaction || !environment.Settings.Interaction)
                {
                    continue;
                }
                bool changed = ExchangeVapor(*body, environment, area);
                changed |= VentGas(*body, environment);
                if (changed)
                {
                    Evaluate(*body);
                    Evaluate(environment);
                }
                Diffuse(*body, environment, area);
                React(*body, &environment, area, balance);
            }
            for (std::size_t first = 0; first < sorted.size(); ++first)
            {
                MatterBody& a = *sorted[first];
                if (!a.Settings.Interaction)
                {
                    continue;
                }
                const double xmax = a.Bounds.Center.x + a.Bounds.Extents.x;
                for (std::size_t second = first + 1; second < sorted.size(); ++second)
                {
                    MatterBody& b = *sorted[second];
                    if (b.Bounds.Center.x - b.Bounds.Extents.x > xmax + 1e-5)
                    {
                        break;
                    }
                    if (!b.Settings.Interaction)
                    {
                        continue;
                    }
                    const double area = ContactArea(a, b);
                    if (area <= 0.0)
                    {
                        continue;
                    }
                    Diffuse(a, b, area);
                    React(a, &b, area, balance);
                    if (!a.Settings.Thermal || !b.Settings.Thermal)
                    {
                        continue;
                    }
                    const double deltaK = b.Sample.TemperatureK - a.Sample.TemperatureK;
                    const double reducedCapacity = 1.0 / (1.0 / Capacity(a) + 1.0 / Capacity(b));
                    const double maximum = std::abs(deltaK) * reducedCapacity;
                    const double energy = std::clamp(ContactConductance(a, b, area) * deltaK * StepSeconds, -maximum, maximum);
                    if (energy == 0.0)
                    {
                        continue;
                    }
                    a.Sample.EnthalpyJ += energy;
                    b.Sample.EnthalpyJ -= energy;
                    a.Sample.HeatFlowW += energy / StepSeconds;
                    b.Sample.HeatFlowW -= energy / StepSeconds;
                    Evaluate(a);
                    Evaluate(b);
                }
            }
            accumulate(1.0);
            balance.MassResidualKg -= balance.ExternalMassKg;
            balance.EnthalpyResidualJ -= balance.ExternalHeatJ + balance.ReactionSourceJ;
        }
    }

    void MatterSimulation::Update(double frameSeconds, bool playing)
    {
        const auto type = ComponentTypeTraits<NaturalScienceComponent>::value();
        const uint64_t stamp = Registry::GetQueryStamp(type);
        if (playing != wasPlaying)
        {
            bodies.clear();
            defaultEnvironmentReady = false;
            accumulator = 0.0;
            droppedSeconds = 0.0;
            balance = {};
            wasPlaying = playing;
        }
        if (stamp != topologyStamp)
        {
            std::erase_if(bodies, [&](const auto& item) {
                return !Registry::IsCurrent(item.second.Owner) ||
                    !ComponentManager::HasComponent<NaturalScienceComponent>(item.first);
            });
            topologyStamp = stamp;
        }
        MatterBody* global = nullptr;
        std::vector<MatterBody*> local;
        std::vector<MatterBody*> sorted;
        std::vector<GasVolumeEntry> volumes;
        for (const EntityID entity : Registry::GetEntitiesByType(type))
        {
            auto& component = ComponentManager::GetComponentUnchecked<NaturalScienceComponent>(entity);
            if (!component.Enabled || component.LaboratoryDisplay)
            {
                bodies.erase(entity);
                continue;
            }
            const auto& settings = component.Matter;
            const bool sceneEnvironment = settings.Role == MatterRole::GlobalEnvironment;
            const bool hasTransform = ComponentManager::HasComponent<TransformComponent>(entity);
            // Only the first scene environment is used. A scene environment needs no position.
            if ((sceneEnvironment && global) || (!sceneEnvironment && !hasTransform))
            {
                bodies.erase(entity);
                continue;
            }
            const auto bounds = hasTransform ? GetBounds(entity) : DirectX::BoundingBox{};
            const auto owner = Registry::GetEntityRef(entity);
            if (settings.Role == MatterRole::Substance && MatterSimulation::UsesGasField(settings))
            {
                bodies.erase(entity);
                volumes.push_back({owner, settings, bounds});
                continue;
            }
            auto [entry, inserted] = bodies.try_emplace(entity);
            auto& body = entry->second;
            if (component.RuntimeInstance == 0)
            {
                component.RuntimeInstance = ++nextInstance;
            }
            if (inserted || !Registry::IsCurrent(body.Owner) ||
                body.Instance != component.RuntimeInstance || body.Source != settings)
            {
                const bool initialized = settings.Role == MatterRole::Substance ?
                    InitializeBody(body, settings, bounds) : InitializeEnvironment(body, settings, bounds, sceneEnvironment);
                if (!initialized)
                {
                    bodies.erase(entry);
                    continue;
                }
                body.Owner = owner;
                body.Instance = component.RuntimeInstance;
                body.Source = settings;
            }
            body.Bounds = bounds;
            if (sceneEnvironment)
            {
                global = &body;
            }
            else if (settings.Role == MatterRole::LocalEnvironment)
            {
                local.push_back(&body);
            }
            else
            {
                sorted.push_back(&body);
            }
        }
        if (!global)
        {
            if (!defaultEnvironmentReady)
            {
                MatterSettings settings;
                settings.Role = MatterRole::GlobalEnvironment;
                defaultEnvironmentReady = InitializeEnvironment(defaultEnvironment, settings, {}, true);
            }
            global = defaultEnvironmentReady ? &defaultEnvironment : nullptr;
        }
        if (!playing || !global)
        {
            sceneGas.Field.Clear();
            sceneGas.Volumes.clear();
            sceneGas.Samples.clear();
            return;
        }
        if (volumes != sceneGas.Volumes)
        {
            // Rebuild once per change; a failed build is not retried until the volumes change again.
            sceneGas.Volumes = volumes;
            BuildSceneGas(volumes, *global, local, sorted);
        }
        if (sorted.empty() && !sceneGas.Field.Valid())
        {
            return;
        }
        std::stable_sort(sorted.begin(), sorted.end(), [](const MatterBody* a, const MatterBody* b) {
            return a->Bounds.Center.x - a->Bounds.Extents.x < b->Bounds.Center.x - b->Bounds.Extents.x;
        });

        // Physical time runs at the scene environment's time scale, decoupled from the frame rate.
        constexpr int MaximumStepsPerFrame = 240;
        const double timeScale = std::clamp(global->Settings.TimeScale, 0.0, 3600.0);
        accumulator += (std::max)(0.0, frameSeconds) * timeScale;
        if (accumulator > MaximumStepsPerFrame * StepSeconds)
        {
            droppedSeconds += accumulator - MaximumStepsPerFrame * StepSeconds;
            accumulator = MaximumStepsPerFrame * StepSeconds;
        }
        sceneGas.FrameMilliseconds = 0.0;
        while (accumulator >= StepSeconds)
        {
            Step(sorted, *global, local);
            accumulator -= StepSeconds;
        }
        balance.DroppedSeconds = droppedSeconds;
        if (sceneGas.Field.Valid())
        {
            balance.DroppedSeconds += sceneGas.Field.Diagnostics().DroppedSeconds;
            for (const auto& volume : sceneGas.Volumes)
            {
                sceneGas.Samples[volume.Owner.Id] = {volume.Owner, GasVolumeSample(volume.Bounds)};
            }
        }
    }

    const MatterSample* MatterSimulation::Sample(EntityID entity)
    {
        if (const auto entry = bodies.find(entity); entry != bodies.end() && Registry::IsCurrent(entry->second.Owner))
        {
            return &entry->second.Sample;
        }
        const auto gas = sceneGas.Samples.find(entity);
        return gas != sceneGas.Samples.end() && Registry::IsCurrent(gas->second.Owner) ? &gas->second.Sample : nullptr;
    }

    const GasField* MatterSimulation::SceneGasField()
    {
        return sceneGas.Field.Valid() ? &sceneGas.Field : nullptr;
    }

    bool MatterSimulation::UsesGasField(const MatterSettings& settings)
    {
        return settings.Role == MatterRole::Substance && settings.InitialState == MatterState::Gas && settings.GasVolume.Enabled;
    }

    bool MatterSimulation::GasVolumeBounds(EntityID entity, DirectX::BoundingBox& volume, DirectX::BoundingBox& domain)
    {
        if (!ComponentManager::HasComponent<NaturalScienceComponent>(entity) ||
            !ComponentManager::HasComponent<TransformComponent>(entity))
        {
            return false;
        }
        const auto& settings = ComponentManager::GetComponentUnchecked<NaturalScienceComponent>(entity).Matter;
        if (!UsesGasField(settings))
        {
            return false;
        }
        const GasVolumeEntry entry{Registry::GetEntityRef(entity), settings, GetBounds(entity)};
        volume = entry.Bounds;
        domain = VolumeDomain(entry);
        return true;
    }

    const MatterBalance& MatterSimulation::LastBalance()
    {
        return balance;
    }

    double MatterSimulation::SaturationPressure(const std::string& substance, double temperatureK)
    {
        const auto* definition = SubstanceDatabase::FindMatterPreset(substance);
        return definition ? Science::SaturationPressure(*definition, temperatureK) : 0.0;
    }
}
