#include "pch.h"

#include "gasfield.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace Science
{
    namespace
    {
        constexpr double AirViscosityPaS = 1.8e-5;  // Dynamic viscosity of air near 20 °C, for Stokes settling.
        constexpr double MaximumStepSeconds = 5.0;
        constexpr int ProjectionIterations = 60;
        constexpr double OverRelaxation = 1.8;

        double Lerp(double a, double b, double t)
        {
            return a + (b - a) * t;
        }

        // Specific enthalpy of condensate at a cell state, including the part of the melting plateau already crossed.
        double CondensateEnthalpy(const GasFieldSpecies& species, double temperatureK, double meltFraction)
        {
            const auto& lower = IntervalAt(species.Condensate, temperatureK, false);
            const auto& upper = IntervalAt(species.Condensate, temperatureK, true);
            if (&lower == &upper)
            {
                return SpecificEnthalpy(lower, temperatureK);
            }
            return Lerp(SpecificEnthalpy(lower, temperatureK), SpecificEnthalpy(upper, temperatureK), meltFraction);
        }
    }

    // ------------------------------------------------------------------ Build

    bool GasField::Build(const GasFieldDescription& description)
    {
        Clear();
        const double pressure = description.Environment.PressurePa;
        for (const SubstanceDefinition* definition : description.Species)
        {
            if (!definition || definition->MolarMassKg <= 0.0)
            {
                Clear();
                return false;
            }
            GasFieldSpecies species;
            species.Definition = definition;

            MatterSettings gasOnly;
            gasOnly.InitialState = MatterState::Gas;
            gasOnly.PhaseTransition = false;
            const PhaseCurve vapor = BuildCurve(*definition, gasOnly, pressure);
            if (vapor.Count != 1 || vapor.Intervals[0].Phase != MatterState::Gas)
            {
                Clear();
                return false;
            }
            species.Vapor = vapor.Intervals[0];

            // The condensate uses the solid and liquid lines of the full curve; the liquid line continues above boiling.
            MatterSettings full;
            full.InitialState = MatterState::Liquid;
            const PhaseCurve curve = BuildCurve(*definition, full, pressure);
            for (std::size_t index = 0; index < curve.Count; ++index)
            {
                if (curve.Intervals[index].Phase != MatterState::Gas)
                {
                    species.Condensate.Intervals[species.Condensate.Count++] = curve.Intervals[index];
                }
            }
            if (species.Condensate.Count > 0)
            {
                species.Condensate.Intervals[species.Condensate.Count - 1].EndK = std::numeric_limits<double>::infinity();
                const auto& phases = definition->Phases;
                species.CondensateDensityKgM3 = phases[static_cast<std::size_t>(MatterState::Liquid)].DensityKgM3 > 0.0 ?
                    phases[static_cast<std::size_t>(MatterState::Liquid)].DensityKgM3 :
                    phases[static_cast<std::size_t>(MatterState::Solid)].DensityKgM3;
                species.Condensable = species.CondensateDensityKgM3 > 0.0 && SaturationPressure(*definition, 300.0) > 0.0;
            }
            m_Species.push_back(species);
        }
        if (m_Species.empty())
        {
            return false;
        }

        const auto& extents = description.Domain.Extents;
        const double longest = 2.0 * (std::max)({extents.x, extents.y, extents.z});
        if (!(longest > 0.0))
        {
            Clear();
            return false;
        }
        const int resolution = std::clamp(description.Resolution, 8, 96);
        m_Cell = longest / resolution;
        const auto cells = [&](float extent) { return (std::max)(4, static_cast<int>(std::ceil(2.0 * extent / m_Cell))); };
        m_Nx = cells(extents.x);
        m_Ny = cells(extents.y);
        m_Nz = cells(extents.z);
        m_Count = static_cast<std::size_t>(m_Nx) * m_Ny * m_Nz;
        const auto& center = description.Domain.Center;
        m_Origin = {static_cast<float>(center.x - 0.5 * m_Nx * m_Cell), static_cast<float>(center.y - 0.5 * m_Ny * m_Cell),
                    static_cast<float>(center.z - 0.5 * m_Nz * m_Cell)};
        m_Domain = {center, {static_cast<float>(0.5 * m_Nx * m_Cell), static_cast<float>(0.5 * m_Ny * m_Cell),
                             static_cast<float>(0.5 * m_Nz * m_Cell)}};
        m_Open = description.OpenBoundary;
        m_ParticleRadius = std::clamp(description.ParticleRadiusM, 1e-7, 1e-2);
        m_Diffusivity = std::clamp(description.DiffusivityM2PerS, 0.0, 10.0);
        m_Environment = description.Environment;
        m_Environment.MoleFractions.resize(m_Species.size(), 0.0);
        m_Sources = description.Sources;

        const std::size_t speciesCount = m_Species.size();
        m_Gas.assign(speciesCount, std::vector<double>(m_Count, 0.0));
        m_Condensate.assign(speciesCount, std::vector<double>(m_Count, 0.0));
        m_Energy.assign(m_Count, 0.0);
        m_Temperature.assign(m_Count, 0.0);
        m_MeltFraction.assign(m_Count, 0.0);
        m_Pressure.assign(m_Count, 0.0);
        m_Buoyancy.assign(m_Count, 0.0);
        m_U.assign(static_cast<std::size_t>(m_Nx + 1) * m_Ny * m_Nz, 0.0);
        m_V.assign(static_cast<std::size_t>(m_Nx) * (m_Ny + 1) * m_Nz, 0.0);
        m_W.assign(static_cast<std::size_t>(m_Nx) * m_Ny * (m_Nz + 1), 0.0);
        BuildGhosts();

        // Every cell starts as the surrounding environment; sources then replace the cells inside them.
        for (int z = 0; z < m_Nz; ++z)
        {
            for (int y = 0; y < m_Ny; ++y)
            {
                for (int x = 0; x < m_Nx; ++x)
                {
                    const std::size_t cell = Index(x, y, z);
                    for (std::size_t s = 0; s < speciesCount; ++s)
                    {
                        m_Gas[s][cell] = m_GhostGas[s][y];
                    }
                    m_Energy[cell] = m_GhostEnergy[y];
                }
            }
        }
        if (m_Open)
        {
            const auto& wind = m_Environment.WindMPerS;
            std::fill(m_U.begin(), m_U.end(), wind[0]);
            std::fill(m_W.begin(), m_W.end(), wind[2]);
        }

        m_SourceCells.assign(m_Sources.size(), {});
        for (std::size_t index = 0; index < m_Sources.size(); ++index)
        {
            auto& source = m_Sources[index];
            source.MassFractions.resize(speciesCount, 0.0);
            double inverseMolarMass = 0.0;
            double fractionSum = 0.0;
            for (std::size_t s = 0; s < speciesCount; ++s)
            {
                inverseMolarMass += source.MassFractions[s] / m_Species[s].Definition->MolarMassKg;
                fractionSum += source.MassFractions[s];
            }
            if (fractionSum <= 0.0 || inverseMolarMass <= 0.0)
            {
                continue;
            }
            const double molarMass = fractionSum / inverseMolarMass;
            for (int z = 0; z < m_Nz; ++z)
            {
                for (int y = 0; y < m_Ny; ++y)
                {
                    for (int x = 0; x < m_Nx; ++x)
                    {
                        const DirectX::XMFLOAT3 center = CellCenter(x, y, z);
                        const auto point = DirectX::XMLoadFloat3(&center);
                        if (source.Bounds.Contains(point) == DirectX::DISJOINT)
                        {
                            continue;
                        }
                        const std::size_t cell = Index(x, y, z);
                        m_SourceCells[index].push_back(cell);
                        // The entity's gas fills its cells at the local hydrostatic pressure.
                        const double density = CellPressure(y) * molarMass / (GasConstant * source.TemperatureK);
                        double energy = 0.0;
                        double mass = 0.0;
                        for (std::size_t s = 0; s < speciesCount; ++s)
                        {
                            const double partial = density * source.MassFractions[s] / fractionSum;
                            m_Gas[s][cell] = partial;
                            energy += partial * SpecificEnthalpy(m_Species[s].Vapor, source.TemperatureK);
                            mass += partial;
                        }
                        m_Energy[cell] = energy + mass * Potential(HeightOfLayer(y));
                    }
                }
            }
        }

        UpdateTemperatures();
        AdjustSaturation();
        UpdateTemperatures();
        UpdateDiagnostics();
        m_InitialMass = m_Diagnostics.MassKg;
        m_InitialEnergy = m_Diagnostics.EnergyJ;
        m_Diagnostics.MassErrorKg = 0.0;
        m_Diagnostics.EnergyErrorJ = 0.0;
        return true;
    }

    void GasField::Clear()
    {
        *this = GasField{};
    }

    // ------------------------------------------------------------------ Geometry and environment

    DirectX::XMFLOAT3 GasField::CellCenter(int x, int y, int z) const
    {
        return {static_cast<float>(m_Origin.x + (x + 0.5) * m_Cell), static_cast<float>(m_Origin.y + (y + 0.5) * m_Cell),
                static_cast<float>(m_Origin.z + (z + 0.5) * m_Cell)};
    }

    double GasField::HeightOfLayer(int y) const
    {
        return m_Origin.y + (y + 0.5) * m_Cell;
    }

    // Gravity acts along the world y axis.
    double GasField::Potential(double height) const
    {
        return -m_Environment.GravityMPerS2[1] * height;
    }

    double GasField::EnvironmentTemperature(double height) const
    {
        return (std::max)(1.0, m_Environment.TemperatureK -
            m_Environment.LapseRateKPerM * (height - m_Environment.ReferenceHeightM));
    }

    double GasField::EnvironmentPressure(double height) const
    {
        double moles = 0.0;
        double mass = 0.0;
        for (std::size_t s = 0; s < m_Species.size(); ++s)
        {
            moles += m_Environment.MoleFractions[s];
            mass += m_Environment.MoleFractions[s] * m_Species[s].Definition->MolarMassKg;
        }
        const double molarMass = moles > 0.0 ? mass / moles : 0.028965;
        const double gasConstant = GasConstant / molarMass;
        const double gravity = -m_Environment.GravityMPerS2[1];
        const double dz = height - m_Environment.ReferenceHeightM;
        const double lapse = m_Environment.LapseRateKPerM;
        const double baseK = (std::max)(1.0, m_Environment.TemperatureK);
        if (std::abs(lapse) < 1e-9)
        {
            return m_Environment.PressurePa * std::exp(-gravity * dz / (gasConstant * baseK));
        }
        const double ratio = EnvironmentTemperature(height) / baseK;
        return m_Environment.PressurePa * std::pow(ratio, gravity / (gasConstant * lapse));
    }

    double GasField::CellPressure(int y) const
    {
        return EnvironmentPressure(HeightOfLayer(y));
    }

    void GasField::BuildGhosts()
    {
        const std::size_t speciesCount = m_Species.size();
        m_GhostGas.assign(speciesCount, std::vector<double>(m_Ny, 0.0));
        m_GhostEnergy.assign(m_Ny, 0.0);
        m_GhostTemperature.assign(m_Ny, 0.0);
        double fractionSum = 0.0;
        for (double fraction : m_Environment.MoleFractions)
        {
            fractionSum += fraction;
        }
        // Condensable vapors keep their saturation ratio at the reference height in every layer, so a cooler
        // layer aloft does not start supersaturated. The other gases keep their mole ratios.
        const double referencePressure = EnvironmentPressure(m_Environment.ReferenceHeightM);
        const double referenceK = EnvironmentTemperature(m_Environment.ReferenceHeightM);
        std::vector<double> saturationRatio(speciesCount, -1.0);
        for (std::size_t s = 0; s < speciesCount && fractionSum > 0.0; ++s)
        {
            const double saturation = m_Species[s].Condensable ? SaturationPressure(*m_Species[s].Definition, referenceK) : 0.0;
            if (saturation > 0.0)
            {
                saturationRatio[s] = (std::min)(1.0, m_Environment.MoleFractions[s] / fractionSum * referencePressure / saturation);
            }
        }
        std::vector<double> fractions(speciesCount, 0.0);
        for (int y = 0; y < m_Ny; ++y)
        {
            const double height = HeightOfLayer(y);
            const double temperature = EnvironmentTemperature(height);
            const double pressure = EnvironmentPressure(height);
            const double moles = pressure / (GasConstant * temperature);
            double vaporFraction = 0.0;
            double otherFraction = 0.0;
            for (std::size_t s = 0; s < speciesCount; ++s)
            {
                if (saturationRatio[s] >= 0.0)
                {
                    fractions[s] = (std::min)(0.99, saturationRatio[s] * SaturationPressure(*m_Species[s].Definition, temperature) / pressure);
                    vaporFraction += fractions[s];
                }
                else
                {
                    otherFraction += fractionSum > 0.0 ? m_Environment.MoleFractions[s] / fractionSum : 0.0;
                }
            }
            const double otherScale = otherFraction > 0.0 ? (std::max)(0.0, 1.0 - vaporFraction) / otherFraction : 0.0;
            for (std::size_t s = 0; s < speciesCount; ++s)
            {
                if (saturationRatio[s] < 0.0)
                {
                    fractions[s] = fractionSum > 0.0 ? m_Environment.MoleFractions[s] / fractionSum * otherScale : 0.0;
                }
            }
            double energy = 0.0;
            double mass = 0.0;
            for (std::size_t s = 0; s < speciesCount; ++s)
            {
                const double density = fractions[s] * moles * m_Species[s].Definition->MolarMassKg;
                m_GhostGas[s][y] = density;
                energy += density * SpecificEnthalpy(m_Species[s].Vapor, temperature);
                mass += density;
            }
            m_GhostEnergy[y] = energy + mass * Potential(height);
            m_GhostTemperature[y] = temperature;
        }
    }

    // ------------------------------------------------------------------ Thermodynamic state of a cell

    double GasField::CellEnthalpy(std::size_t cell, double temperatureK, bool upper) const
    {
        double enthalpy = 0.0;
        for (std::size_t s = 0; s < m_Species.size(); ++s)
        {
            enthalpy += m_Gas[s][cell] * SpecificEnthalpy(m_Species[s].Vapor, temperatureK);
            const double condensate = m_Condensate[s][cell];
            if (condensate > 0.0)
            {
                enthalpy += condensate * SpecificEnthalpy(IntervalAt(m_Species[s].Condensate, temperatureK, upper), temperatureK);
            }
        }
        return enthalpy;
    }

    // Inverts the piecewise-linear enthalpy of the cell. Melting points of present condensate are plateaus.
    GasField::CellState GasField::Solve(std::size_t cell) const
    {
        double mass = 0.0;
        std::array<double, 8> breakpoints{};
        std::size_t breakpointCount = 0;
        for (std::size_t s = 0; s < m_Species.size(); ++s)
        {
            mass += m_Gas[s][cell] + m_Condensate[s][cell];
            const auto& curve = m_Species[s].Condensate;
            if (m_Condensate[s][cell] > 0.0 && breakpointCount < breakpoints.size())
            {
                for (std::size_t index = 1; index < curve.Count && breakpointCount < breakpoints.size(); ++index)
                {
                    breakpoints[breakpointCount++] = curve.Intervals[index].StartK;
                }
            }
        }
        if (mass <= 0.0)
        {
            return {0.0, 0.0};
        }
        std::sort(breakpoints.begin(), breakpoints.begin() + breakpointCount);
        const int layer = static_cast<int>((cell / m_Nx) % m_Ny);
        const double enthalpy = m_Energy[cell] - mass * Potential(HeightOfLayer(layer));

        double lowerK = 0.0;
        double lowerEnergy = CellEnthalpy(cell, 0.0, false);
        for (std::size_t index = 0; index < breakpointCount; ++index)
        {
            const double breakK = breakpoints[index];
            if (breakK <= lowerK)
            {
                continue;
            }
            const double below = CellEnthalpy(cell, breakK, false);
            if (enthalpy <= below)
            {
                const double ratio = below > lowerEnergy ? (enthalpy - lowerEnergy) / (below - lowerEnergy) : 0.0;
                return {(std::max)(1.0, Lerp(lowerK, breakK, std::clamp(ratio, 0.0, 1.0))), 0.0};
            }
            const double above = CellEnthalpy(cell, breakK, true);
            if (enthalpy <= above)
            {
                return {breakK, above > below ? (enthalpy - below) / (above - below) : 1.0};
            }
            lowerK = breakK;
            lowerEnergy = above;
        }
        double capacity = 0.0;
        for (std::size_t s = 0; s < m_Species.size(); ++s)
        {
            capacity += m_Gas[s][cell] * m_Species[s].Vapor.SpecificHeat;
            if (m_Condensate[s][cell] > 0.0)
            {
                const auto& curve = m_Species[s].Condensate;
                capacity += m_Condensate[s][cell] * IntervalAt(curve, lowerK + 1.0, true).SpecificHeat;
            }
        }
        const double temperature = lowerK + (enthalpy - lowerEnergy) / capacity;
        return {(std::max)(1.0, temperature), breakpointCount > 0 ? 1.0 : 0.0};
    }

    void GasField::UpdateTemperatures()
    {
        for (std::size_t cell = 0; cell < m_Count; ++cell)
        {
            const CellState state = Solve(cell);
            m_Temperature[cell] = state.TemperatureK;
            m_MeltFraction[cell] = state.MeltFraction;
        }
    }

    // Saturation adjustment: each condensable species reaches its saturation vapor pressure, or all of its
    // condensate evaporates. The static energy is unchanged, so latent heat warms or cools the cell.
    void GasField::AdjustSaturation()
    {
        for (std::size_t s = 0; s < m_Species.size(); ++s)
        {
            const auto& species = m_Species[s];
            if (!species.Condensable)
            {
                continue;
            }
            const double molarMass = species.Definition->MolarMassKg;
            for (int z = 0; z < m_Nz; ++z)
            {
                for (int y = 0; y < m_Ny; ++y)
                {
                    const double pressure = CellPressure(y);
                    for (int x = 0; x < m_Nx; ++x)
                    {
                        const std::size_t cell = Index(x, y, z);
                        double otherMoles = 0.0;
                        for (std::size_t other = 0; other < m_Species.size(); ++other)
                        {
                            if (other != s)
                            {
                                otherMoles += m_Gas[other][cell] / m_Species[other].Definition->MolarMassKg;
                            }
                        }
                        // Vapor density at saturation, for the other gases present at this pressure.
                        const auto saturated = [&](double temperatureK) {
                            const double saturation = SaturationPressure(*species.Definition, temperatureK);
                            if (saturation >= 0.999 * pressure)
                            {
                                return std::numeric_limits<double>::infinity();
                            }
                            return otherMoles * saturation / (pressure - saturation) * molarMass;
                        };
                        const double vapor = m_Gas[s][cell];
                        const double condensate = m_Condensate[s][cell];
                        if (condensate <= 0.0 && vapor <= saturated(m_Temperature[cell]))
                        {
                            continue;
                        }
                        const auto excess = [&](double condensed) {
                            m_Gas[s][cell] = vapor - condensed;
                            m_Condensate[s][cell] = condensate + condensed;
                            return (vapor - condensed) - saturated(Solve(cell).TemperatureK);
                        };
                        double low = -condensate;
                        double high = vapor;
                        double condensed = low;
                        if (excess(low) > 0.0)
                        {
                            for (int iteration = 0; iteration < 40; ++iteration)
                            {
                                condensed = 0.5 * (low + high);
                                (excess(condensed) > 0.0 ? low : high) = condensed;
                            }
                            condensed = 0.5 * (low + high);
                        }
                        m_Gas[s][cell] = (std::max)(0.0, vapor - condensed);
                        m_Condensate[s][cell] = (std::max)(0.0, condensate + condensed);
                        const CellState state = Solve(cell);
                        m_Temperature[cell] = state.TemperatureK;
                        m_MeltFraction[cell] = state.MeltFraction;
                    }
                }
            }
        }
    }

    // ------------------------------------------------------------------ Time stepping

    double GasField::StableStep() const
    {
        double speed = 0.0;
        for (const auto* faces : {&m_U, &m_V, &m_W})
        {
            for (double velocity : *faces)
            {
                speed = (std::max)(speed, std::abs(velocity));
            }
        }
        double step = MaximumStepSeconds;
        if (speed > 0.0)
        {
            step = (std::min)(step, 0.3 * m_Cell / speed); // Sum over three axes stays below one cell.
        }
        if (m_Diffusivity > 0.0)
        {
            step = (std::min)(step, 0.15 * m_Cell * m_Cell / m_Diffusivity);
        }
        const double gravity = std::abs(m_Environment.GravityMPerS2[1]);
        for (const auto& species : m_Species)
        {
            if (species.Condensable)
            {
                const double settling = 2.0 / 9.0 * species.CondensateDensityKgM3 * gravity * m_ParticleRadius *
                    m_ParticleRadius / AirViscosityPaS;
                if (settling > 0.0)
                {
                    step = (std::min)(step, 0.9 * m_Cell / settling);
                }
            }
        }
        return (std::max)(step, 1e-4);
    }

    void GasField::Advance(double seconds, double budgetMilliseconds, const GasFieldEnvironment& environment,
                           std::vector<double>& boundarySpeciesKg, double& boundaryEnthalpyJ)
    {
        if (!Valid() || !(seconds > 0.0))
        {
            return;
        }
        m_Environment.TemperatureK = environment.TemperatureK;
        m_Environment.PressurePa = environment.PressurePa;
        m_Environment.ReferenceHeightM = environment.ReferenceHeightM;
        m_Environment.LapseRateKPerM = environment.LapseRateKPerM;
        m_Environment.GravityMPerS2 = environment.GravityMPerS2;
        m_Environment.WindMPerS = environment.WindMPerS;
        m_Environment.MoleFractions = environment.MoleFractions;
        m_Environment.MoleFractions.resize(m_Species.size(), 0.0);
        BuildGhosts();
        boundarySpeciesKg.resize(m_Species.size(), 0.0);

        const auto start = std::chrono::steady_clock::now();
        m_Accumulator += seconds;
        double step = StableStep();
        while (m_Accumulator >= step)
        {
            const double elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            if (elapsed > budgetMilliseconds)
            {
                // Keep the field responsive: skip the time it could not afford rather than fall further behind.
                m_Diagnostics.DroppedSeconds += m_Accumulator;
                m_Accumulator = 0.0;
                break;
            }
            Substep(step, boundarySpeciesKg, boundaryEnthalpyJ);
            m_Accumulator -= step;
            m_Diagnostics.SimulatedSeconds += step;
            step = StableStep();
        }
        m_Diagnostics.StepSeconds = step;
        UpdateDiagnostics();
    }

    void GasField::Substep(double dt, std::vector<double>& boundarySpeciesKg, double& boundaryEnthalpyJ)
    {
        Emit(dt);
        TransportScalars(dt, boundarySpeciesKg, boundaryEnthalpyJ);
        Diffuse(dt);
        UpdateTemperatures();
        Settle(dt);
        UpdateTemperatures();
        AdjustSaturation();
        AdvectVelocity(dt);
        ApplyBuoyancy(dt);
        Project(dt);
    }

    void GasField::Emit(double dt)
    {
        const double volume = m_Cell * m_Cell * m_Cell;
        for (std::size_t index = 0; index < m_Sources.size(); ++index)
        {
            const auto& source = m_Sources[index];
            const auto& cells = m_SourceCells[index];
            if (source.EmissionKgPerS <= 0.0 || cells.empty())
            {
                continue;
            }
            double fractionSum = 0.0;
            for (double fraction : source.MassFractions)
            {
                fractionSum += fraction;
            }
            if (fractionSum <= 0.0)
            {
                continue;
            }
            const double densityPerCell = source.EmissionKgPerS * dt / (volume * cells.size());
            for (std::size_t cell : cells)
            {
                const int layer = static_cast<int>((cell / m_Nx) % m_Ny);
                const double potential = Potential(HeightOfLayer(layer));
                double energy = 0.0;
                for (std::size_t s = 0; s < m_Species.size(); ++s)
                {
                    const double added = densityPerCell * source.MassFractions[s] / fractionSum;
                    m_Gas[s][cell] += added;
                    energy += added * (SpecificEnthalpy(m_Species[s].Vapor, source.TemperatureK) + potential);
                }
                m_Energy[cell] += energy;
                m_Diagnostics.SourceMassKg += densityPerCell * volume;
                m_Diagnostics.SourceEnergyJ += energy * volume;
            }
        }
    }

    // Donor-cell fluxes through every face, computed from the state at the start of the step.
    void GasField::TransportScalars(double dt, std::vector<double>& boundarySpeciesKg, double& boundaryEnthalpyJ)
    {
        const std::size_t speciesCount = m_Species.size();
        std::vector<std::vector<double>> gasChange(speciesCount, std::vector<double>(m_Count, 0.0));
        std::vector<std::vector<double>> condensateChange(speciesCount, std::vector<double>(m_Count, 0.0));
        std::vector<double> energyChange(m_Count, 0.0);
        const double courant = dt / m_Cell;

        // Moves the upwind contents through one face. A side of -1 is outside the domain (open boundary).
        const auto exchange = [&](double velocity, std::ptrdiff_t lower, std::ptrdiff_t upper, int layer) {
            if (velocity == 0.0)
            {
                return;
            }
            const std::ptrdiff_t donor = velocity > 0.0 ? lower : upper;
            const std::ptrdiff_t receiver = velocity > 0.0 ? upper : lower;
            const double amount = std::abs(velocity) * courant;
            double massFlux = 0.0;
            double energyFlux = donor >= 0 ? m_Energy[donor] * amount : m_GhostEnergy[layer] * amount;
            for (std::size_t s = 0; s < speciesCount; ++s)
            {
                const double gas = (donor >= 0 ? m_Gas[s][donor] : m_GhostGas[s][layer]) * amount;
                const double condensate = donor >= 0 ? m_Condensate[s][donor] * amount : 0.0;
                if (donor >= 0)
                {
                    gasChange[s][donor] -= gas;
                    condensateChange[s][donor] -= condensate;
                }
                if (receiver >= 0)
                {
                    gasChange[s][receiver] += gas;
                    condensateChange[s][receiver] += condensate;
                }
                else
                {
                    // Gas and condensate leaving the field join the surrounding environment as gas.
                    boundarySpeciesKg[s] += (gas + condensate) * m_Cell * m_Cell * m_Cell;
                }
                if (donor < 0)
                {
                    boundarySpeciesKg[s] -= gas * m_Cell * m_Cell * m_Cell;
                }
                massFlux += gas + condensate;
            }
            if (donor >= 0)
            {
                energyChange[donor] -= energyFlux;
            }
            if (receiver >= 0)
            {
                energyChange[receiver] += energyFlux;
            }
            if (donor >= 0 && receiver >= 0)
            {
                return;
            }
            const double sign = receiver < 0 ? 1.0 : -1.0; // Positive when leaving the field.
            const double volume = m_Cell * m_Cell * m_Cell;
            const double enthalpy = (energyFlux - massFlux * Potential(HeightOfLayer(layer))) * volume;
            boundaryEnthalpyJ += sign * enthalpy;
            m_Diagnostics.BoundaryMassKg -= sign * massFlux * volume;
            m_Diagnostics.BoundaryEnergyJ -= sign * energyFlux * volume;
        };

        for (int z = 0; z < m_Nz; ++z)
        {
            for (int y = 0; y < m_Ny; ++y)
            {
                for (int x = 0; x <= m_Nx; ++x)
                {
                    const bool boundary = x == 0 || x == m_Nx;
                    if (boundary && !m_Open)
                    {
                        continue;
                    }
                    const std::ptrdiff_t lower = x > 0 ? static_cast<std::ptrdiff_t>(Index(x - 1, y, z)) : -1;
                    const std::ptrdiff_t upper = x < m_Nx ? static_cast<std::ptrdiff_t>(Index(x, y, z)) : -1;
                    exchange(m_U[FaceX(x, y, z)], lower, upper, y);
                }
            }
        }
        for (int z = 0; z < m_Nz; ++z)
        {
            for (int y = 0; y <= m_Ny; ++y)
            {
                for (int x = 0; x < m_Nx; ++x)
                {
                    const bool boundary = y == 0 || y == m_Ny;
                    if (boundary && !m_Open)
                    {
                        continue;
                    }
                    const std::ptrdiff_t lower = y > 0 ? static_cast<std::ptrdiff_t>(Index(x, y - 1, z)) : -1;
                    const std::ptrdiff_t upper = y < m_Ny ? static_cast<std::ptrdiff_t>(Index(x, y, z)) : -1;
                    // Ghost layers above and below the field continue the environment profile at the edge layer.
                    exchange(m_V[FaceY(x, y, z)], lower, upper, std::clamp(y - (m_V[FaceY(x, y, z)] > 0.0 ? 1 : 0), 0, m_Ny - 1));
                }
            }
        }
        for (int z = 0; z <= m_Nz; ++z)
        {
            for (int y = 0; y < m_Ny; ++y)
            {
                for (int x = 0; x < m_Nx; ++x)
                {
                    const bool boundary = z == 0 || z == m_Nz;
                    if (boundary && !m_Open)
                    {
                        continue;
                    }
                    const std::ptrdiff_t lower = z > 0 ? static_cast<std::ptrdiff_t>(Index(x, y, z - 1)) : -1;
                    const std::ptrdiff_t upper = z < m_Nz ? static_cast<std::ptrdiff_t>(Index(x, y, z)) : -1;
                    exchange(m_W[FaceZ(x, y, z)], lower, upper, y);
                }
            }
        }

        for (std::size_t cell = 0; cell < m_Count; ++cell)
        {
            for (std::size_t s = 0; s < speciesCount; ++s)
            {
                m_Gas[s][cell] = (std::max)(0.0, m_Gas[s][cell] + gasChange[s][cell]);
                m_Condensate[s][cell] = (std::max)(0.0, m_Condensate[s][cell] + condensateChange[s][cell]);
            }
            m_Energy[cell] += energyChange[cell];
        }
    }

    // Molecular diffusion of species and heat between neighboring cells (Lewis number 1).
    void GasField::Diffuse(double dt)
    {
        if (m_Diffusivity <= 0.0)
        {
            return;
        }
        const std::size_t speciesCount = m_Species.size();
        const double rate = m_Diffusivity * dt / (m_Cell * m_Cell);
        std::vector<std::vector<double>> gasChange(speciesCount, std::vector<double>(m_Count, 0.0));
        std::vector<double> energyChange(m_Count, 0.0);
        const auto exchange = [&](std::size_t a, std::size_t b, int layerA, int layerB) {
            const double potentialA = Potential(HeightOfLayer(layerA));
            const double potentialB = Potential(HeightOfLayer(layerB));
            double capacityA = 0.0;
            double capacityB = 0.0;
            for (std::size_t s = 0; s < speciesCount; ++s)
            {
                const auto& vapor = m_Species[s].Vapor;
                capacityA += m_Gas[s][a] * vapor.SpecificHeat;
                capacityB += m_Gas[s][b] * vapor.SpecificHeat;
                const double moved = rate * (m_Gas[s][a] - m_Gas[s][b]);
                if (moved == 0.0)
                {
                    continue;
                }
                // The diffusing gas carries its enthalpy and potential energy from the donor cell.
                const bool fromA = moved > 0.0;
                const double temperature = fromA ? m_Temperature[a] : m_Temperature[b];
                const double energy = std::abs(moved) * (SpecificEnthalpy(vapor, temperature) + (fromA ? potentialA : potentialB));
                gasChange[s][a] -= moved;
                gasChange[s][b] += moved;
                energyChange[a] += fromA ? -energy : energy;
                energyChange[b] += fromA ? energy : -energy;
            }
            // Heat conduction with the thermal diffusivity equal to the mass diffusivity.
            const double conductance = rate * 0.5 * (capacityA + capacityB);
            const double heat = conductance * (m_Temperature[a] - m_Temperature[b]);
            energyChange[a] -= heat;
            energyChange[b] += heat;
        };
        for (int z = 0; z < m_Nz; ++z)
        {
            for (int y = 0; y < m_Ny; ++y)
            {
                for (int x = 0; x < m_Nx; ++x)
                {
                    const std::size_t cell = Index(x, y, z);
                    if (x + 1 < m_Nx)
                    {
                        exchange(cell, Index(x + 1, y, z), y, y);
                    }
                    if (y + 1 < m_Ny)
                    {
                        exchange(cell, Index(x, y + 1, z), y, y + 1);
                    }
                    if (z + 1 < m_Nz)
                    {
                        exchange(cell, Index(x, y, z + 1), y, y);
                    }
                }
            }
        }
        for (std::size_t cell = 0; cell < m_Count; ++cell)
        {
            for (std::size_t s = 0; s < speciesCount; ++s)
            {
                m_Gas[s][cell] = (std::max)(0.0, m_Gas[s][cell] + gasChange[s][cell]);
            }
            m_Energy[cell] += energyChange[cell];
        }
    }

    // Suspended condensate falls relative to the gas at its Stokes terminal velocity.
    void GasField::Settle(double dt)
    {
        const double gravity = m_Environment.GravityMPerS2[1];
        if (gravity == 0.0)
        {
            return;
        }
        const int down = gravity < 0.0 ? -1 : 1;
        const double volume = m_Cell * m_Cell * m_Cell;
        for (std::size_t s = 0; s < m_Species.size(); ++s)
        {
            const auto& species = m_Species[s];
            if (!species.Condensable)
            {
                continue;
            }
            const double speed = 2.0 / 9.0 * species.CondensateDensityKgM3 * std::abs(gravity) * m_ParticleRadius *
                m_ParticleRadius / AirViscosityPaS;
            const double fraction = (std::min)(1.0, speed * dt / m_Cell);
            if (fraction <= 0.0)
            {
                continue;
            }
            auto& condensate = m_Condensate[s];
            std::vector<double> moved(m_Count, 0.0);
            for (std::size_t cell = 0; cell < m_Count; ++cell)
            {
                moved[cell] = condensate[cell] * fraction;
            }
            for (int z = 0; z < m_Nz; ++z)
            {
                for (int y = 0; y < m_Ny; ++y)
                {
                    for (int x = 0; x < m_Nx; ++x)
                    {
                        const std::size_t cell = Index(x, y, z);
                        const double mass = moved[cell];
                        if (mass <= 0.0)
                        {
                            continue;
                        }
                        const int target = y + down;
                        const bool outside = target < 0 || target >= m_Ny;
                        if (outside && !m_Open)
                        {
                            continue; // Rests on the floor of a closed field.
                        }
                        // The particles keep their enthalpy and potential energy; the lost potential becomes heat below.
                        const double energy = mass * (CondensateEnthalpy(species, m_Temperature[cell], m_MeltFraction[cell]) +
                            Potential(HeightOfLayer(y)));
                        condensate[cell] -= mass;
                        m_Energy[cell] -= energy;
                        if (outside)
                        {
                            m_Diagnostics.PrecipitationMassKg += mass * volume;
                            m_Diagnostics.PrecipitationEnergyJ += energy * volume;
                            continue;
                        }
                        const std::size_t below = Index(x, target, z);
                        condensate[below] += mass;
                        m_Energy[below] += energy;
                    }
                }
            }
        }
    }

    // ------------------------------------------------------------------ Velocity

    double GasField::SampleFace(const std::vector<double>& face, int axis, double x, double y, double z) const
    {
        double gx = (x - m_Origin.x) / m_Cell - (axis == 0 ? 0.0 : 0.5);
        double gy = (y - m_Origin.y) / m_Cell - (axis == 1 ? 0.0 : 0.5);
        double gz = (z - m_Origin.z) / m_Cell - (axis == 2 ? 0.0 : 0.5);
        const int sx = m_Nx + (axis == 0 ? 1 : 0);
        const int sy = m_Ny + (axis == 1 ? 1 : 0);
        const int sz = m_Nz + (axis == 2 ? 1 : 0);
        gx = std::clamp(gx, 0.0, sx - 1.0);
        gy = std::clamp(gy, 0.0, sy - 1.0);
        gz = std::clamp(gz, 0.0, sz - 1.0);
        const int x0 = (std::min)(static_cast<int>(gx), sx - 2 < 0 ? 0 : sx - 2);
        const int y0 = (std::min)(static_cast<int>(gy), sy - 2 < 0 ? 0 : sy - 2);
        const int z0 = (std::min)(static_cast<int>(gz), sz - 2 < 0 ? 0 : sz - 2);
        const double tx = gx - x0, ty = gy - y0, tz = gz - z0;
        const auto at = [&](int i, int j, int k) {
            return face[(static_cast<std::size_t>(k) * sy + j) * sx + i];
        };
        const int x1 = (std::min)(x0 + 1, sx - 1), y1 = (std::min)(y0 + 1, sy - 1), z1 = (std::min)(z0 + 1, sz - 1);
        const double c00 = Lerp(at(x0, y0, z0), at(x1, y0, z0), tx);
        const double c10 = Lerp(at(x0, y1, z0), at(x1, y1, z0), tx);
        const double c01 = Lerp(at(x0, y0, z1), at(x1, y0, z1), tx);
        const double c11 = Lerp(at(x0, y1, z1), at(x1, y1, z1), tx);
        return Lerp(Lerp(c00, c10, ty), Lerp(c01, c11, ty), tz);
    }

    // Semi-Lagrangian advection of the face velocities.
    void GasField::AdvectVelocity(double dt)
    {
        const auto advect = [&](const std::vector<double>& source, std::vector<double>& target, int axis) {
            const int sx = m_Nx + (axis == 0 ? 1 : 0);
            const int sy = m_Ny + (axis == 1 ? 1 : 0);
            const int sz = m_Nz + (axis == 2 ? 1 : 0);
            for (int k = 0; k < sz; ++k)
            {
                for (int j = 0; j < sy; ++j)
                {
                    for (int i = 0; i < sx; ++i)
                    {
                        const double x = m_Origin.x + (i + (axis == 0 ? 0.0 : 0.5)) * m_Cell;
                        const double y = m_Origin.y + (j + (axis == 1 ? 0.0 : 0.5)) * m_Cell;
                        const double z = m_Origin.z + (k + (axis == 2 ? 0.0 : 0.5)) * m_Cell;
                        const double u = SampleFace(m_U, 0, x, y, z);
                        const double v = SampleFace(m_V, 1, x, y, z);
                        const double w = SampleFace(m_W, 2, x, y, z);
                        target[(static_cast<std::size_t>(k) * sy + j) * sx + i] =
                            SampleFace(source, axis, x - dt * u, y - dt * v, z - dt * w);
                    }
                }
            }
        };
        std::vector<double> u(m_U.size()), v(m_V.size()), w(m_W.size());
        advect(m_U, u, 0);
        advect(m_V, v, 1);
        advect(m_W, w, 2);
        m_U.swap(u);
        m_V.swap(v);
        m_W.swap(w);
    }

    // Buoyancy from the ideal-gas density at the cell temperature and hydrostatic pressure, plus condensate
    // loading, relative to the mean of the same layer.
    void GasField::ApplyBuoyancy(double dt)
    {
        const double gravity = m_Environment.GravityMPerS2[1];
        std::vector<double> density(m_Count, 0.0);
        for (int y = 0; y < m_Ny; ++y)
        {
            const double pressure = CellPressure(y);
            double layerSum = 0.0;
            for (int z = 0; z < m_Nz; ++z)
            {
                for (int x = 0; x < m_Nx; ++x)
                {
                    const std::size_t cell = Index(x, y, z);
                    double gasMass = 0.0;
                    double moles = 0.0;
                    double condensate = 0.0;
                    for (std::size_t s = 0; s < m_Species.size(); ++s)
                    {
                        gasMass += m_Gas[s][cell];
                        moles += m_Gas[s][cell] / m_Species[s].Definition->MolarMassKg;
                        condensate += m_Condensate[s][cell];
                    }
                    const double molarMass = moles > 0.0 ? gasMass / moles : 0.0;
                    density[cell] = pressure * molarMass / (GasConstant * (std::max)(1.0, m_Temperature[cell])) + condensate;
                    layerSum += density[cell];
                }
            }
            const double mean = layerSum / (static_cast<double>(m_Nx) * m_Nz);
            for (int z = 0; z < m_Nz; ++z)
            {
                for (int x = 0; x < m_Nx; ++x)
                {
                    const std::size_t cell = Index(x, y, z);
                    m_Buoyancy[cell] = mean > 0.0 ? (density[cell] - mean) / mean : 0.0;
                }
            }
        }
        for (int z = 0; z < m_Nz; ++z)
        {
            for (int y = 1; y < m_Ny; ++y)
            {
                for (int x = 0; x < m_Nx; ++x)
                {
                    const double relative = 0.5 * (m_Buoyancy[Index(x, y - 1, z)] + m_Buoyancy[Index(x, y, z)]);
                    m_V[FaceY(x, y, z)] += dt * gravity * relative;
                }
            }
        }
    }

    // Pressure projection to a divergence-free velocity. Walls have zero normal velocity; open faces have zero
    // dynamic pressure outside, so gas can leave and enter.
    void GasField::Project(double dt)
    {
        if (!m_Open)
        {
            for (int z = 0; z < m_Nz; ++z)
            {
                for (int y = 0; y < m_Ny; ++y)
                {
                    m_U[FaceX(0, y, z)] = m_U[FaceX(m_Nx, y, z)] = 0.0;
                }
                for (int x = 0; x < m_Nx; ++x)
                {
                    m_V[FaceY(x, 0, z)] = m_V[FaceY(x, m_Ny, z)] = 0.0;
                }
            }
            for (int y = 0; y < m_Ny; ++y)
            {
                for (int x = 0; x < m_Nx; ++x)
                {
                    m_W[FaceZ(x, y, 0)] = m_W[FaceZ(x, y, m_Nz)] = 0.0;
                }
            }
        }
        std::vector<double> divergence(m_Count);
        for (int z = 0; z < m_Nz; ++z)
        {
            for (int y = 0; y < m_Ny; ++y)
            {
                for (int x = 0; x < m_Nx; ++x)
                {
                    divergence[Index(x, y, z)] = (m_U[FaceX(x + 1, y, z)] - m_U[FaceX(x, y, z)] + m_V[FaceY(x, y + 1, z)] -
                                                  m_V[FaceY(x, y, z)] + m_W[FaceZ(x, y, z + 1)] - m_W[FaceZ(x, y, z)]) /
                        m_Cell;
                }
            }
        }
        const double scale = m_Cell * m_Cell / dt;
        for (int iteration = 0; iteration < ProjectionIterations; ++iteration)
        {
            for (int color = 0; color < 2; ++color)
            {
                for (int z = 0; z < m_Nz; ++z)
                {
                    for (int y = 0; y < m_Ny; ++y)
                    {
                        for (int x = (y + z + color) & 1; x < m_Nx; x += 2)
                        {
                            double sum = 0.0;
                            int count = 0;
                            const auto neighbor = [&](bool inside, int i, int j, int k) {
                                if (inside)
                                {
                                    sum += m_Pressure[Index(i, j, k)];
                                    ++count;
                                }
                                else if (m_Open)
                                {
                                    ++count; // Zero pressure outside an open boundary.
                                }
                            };
                            neighbor(x > 0, x - 1, y, z);
                            neighbor(x + 1 < m_Nx, x + 1, y, z);
                            neighbor(y > 0, x, y - 1, z);
                            neighbor(y + 1 < m_Ny, x, y + 1, z);
                            neighbor(z > 0, x, y, z - 1);
                            neighbor(z + 1 < m_Nz, x, y, z + 1);
                            if (count == 0)
                            {
                                continue;
                            }
                            const std::size_t cell = Index(x, y, z);
                            const double solved = (sum - scale * divergence[cell]) / count;
                            m_Pressure[cell] += OverRelaxation * (solved - m_Pressure[cell]);
                        }
                    }
                }
            }
        }
        if (!m_Open)
        {
            // A closed field fixes pressure only up to a constant; keep the mean at zero.
            double mean = 0.0;
            for (double value : m_Pressure)
            {
                mean += value;
            }
            mean /= static_cast<double>(m_Count);
            for (double& value : m_Pressure)
            {
                value -= mean;
            }
        }
        const double factor = dt / m_Cell;
        const auto pressureAt = [&](int x, int y, int z) {
            const bool inside = x >= 0 && y >= 0 && z >= 0 && x < m_Nx && y < m_Ny && z < m_Nz;
            return inside ? m_Pressure[Index(x, y, z)] : 0.0;
        };
        for (int z = 0; z < m_Nz; ++z)
        {
            for (int y = 0; y < m_Ny; ++y)
            {
                for (int x = 0; x <= m_Nx; ++x)
                {
                    if ((x == 0 || x == m_Nx) && !m_Open)
                    {
                        continue;
                    }
                    m_U[FaceX(x, y, z)] -= factor * (pressureAt(x, y, z) - pressureAt(x - 1, y, z));
                }
            }
        }
        for (int z = 0; z < m_Nz; ++z)
        {
            for (int y = 0; y <= m_Ny; ++y)
            {
                for (int x = 0; x < m_Nx; ++x)
                {
                    if ((y == 0 || y == m_Ny) && !m_Open)
                    {
                        continue;
                    }
                    m_V[FaceY(x, y, z)] -= factor * (pressureAt(x, y, z) - pressureAt(x, y - 1, z));
                }
            }
        }
        for (int z = 0; z <= m_Nz; ++z)
        {
            for (int y = 0; y < m_Ny; ++y)
            {
                for (int x = 0; x < m_Nx; ++x)
                {
                    if ((z == 0 || z == m_Nz) && !m_Open)
                    {
                        continue;
                    }
                    m_W[FaceZ(x, y, z)] -= factor * (pressureAt(x, y, z) - pressureAt(x, y, z - 1));
                }
            }
        }
    }

    // ------------------------------------------------------------------ Coupling with bodies

    GasFieldPatch GasField::Gather(const DirectX::BoundingBox& bounds) const
    {
        GasFieldPatch patch;
        patch.SpeciesMassKg.assign(m_Species.size(), 0.0);
        patch.CondensateMassKg.assign(m_Species.size(), 0.0);
        if (!Valid())
        {
            return patch;
        }
        // Cells within half a cell of the body surface exchange with it.
        DirectX::BoundingBox reach = bounds;
        reach.Extents = {bounds.Extents.x + static_cast<float>(0.5 * m_Cell), bounds.Extents.y + static_cast<float>(0.5 * m_Cell),
                         bounds.Extents.z + static_cast<float>(0.5 * m_Cell)};
        const auto range = [&](float center, float extent, float origin, int count, int& first, int& last) {
            first = std::clamp(static_cast<int>(std::floor((center - extent - origin) / m_Cell)), 0, count - 1);
            last = std::clamp(static_cast<int>(std::floor((center + extent - origin) / m_Cell)), 0, count - 1);
        };
        int x0, x1, y0, y1, z0, z1;
        range(reach.Center.x, reach.Extents.x, m_Origin.x, m_Nx, x0, x1);
        range(reach.Center.y, reach.Extents.y, m_Origin.y, m_Ny, y0, y1);
        range(reach.Center.z, reach.Extents.z, m_Origin.z, m_Nz, z0, z1);
        const double volume = m_Cell * m_Cell * m_Cell;
        double weightedTemperature = 0.0;
        double totalMass = 0.0;
        for (int z = z0; z <= z1; ++z)
        {
            for (int y = y0; y <= y1; ++y)
            {
                for (int x = x0; x <= x1; ++x)
                {
                    const std::size_t cell = Index(x, y, z);
                    patch.Cells.push_back(cell);
                    double cellMass = 0.0;
                    for (std::size_t s = 0; s < m_Species.size(); ++s)
                    {
                        const double mass = m_Gas[s][cell] * volume;
                        patch.SpeciesMassKg[s] += mass;
                        patch.EnthalpyJ += mass * SpecificEnthalpy(m_Species[s].Vapor, m_Temperature[cell]);
                        patch.CondensateMassKg[s] += m_Condensate[s][cell] * volume;
                        cellMass += mass;
                    }
                    weightedTemperature += cellMass * m_Temperature[cell];
                    totalMass += cellMass;
                    patch.PressurePa += CellPressure(y);
                    patch.VolumeM3 += volume;
                }
            }
        }
        patch.PressurePa /= static_cast<double>(patch.Cells.size());
        patch.TemperatureK = totalMass > 0.0 ? weightedTemperature / totalMass : 0.0;
        return patch;
    }

    double GasField::Scatter(const GasFieldPatch& patch, const std::vector<double>& speciesDeltaKg, double enthalpyDeltaJ)
    {
        if (patch.Cells.empty())
        {
            return 0.0;
        }
        const double volume = m_Cell * m_Cell * m_Cell;
        const double cells = static_cast<double>(patch.Cells.size());
        double potentialJ = 0.0;
        double massKg = 0.0;
        for (std::size_t s = 0; s < m_Species.size() && s < speciesDeltaKg.size(); ++s)
        {
            const double delta = speciesDeltaKg[s];
            if (delta == 0.0)
            {
                continue;
            }
            for (std::size_t cell : patch.Cells)
            {
                // Removal follows where the species is; addition spreads evenly over the patch.
                const double share = delta < 0.0 ?
                    (patch.SpeciesMassKg[s] > 0.0 ? m_Gas[s][cell] * volume / patch.SpeciesMassKg[s] : 0.0) : 1.0 / cells;
                const double mass = (std::max)(delta * share, -m_Gas[s][cell] * volume);
                m_Gas[s][cell] += mass / volume;
                const int layer = static_cast<int>((cell / m_Nx) % m_Ny);
                const double potential = mass * Potential(HeightOfLayer(layer));
                m_Energy[cell] += potential / volume;
                potentialJ += potential;
                massKg += mass;
            }
        }
        for (std::size_t cell : patch.Cells)
        {
            m_Energy[cell] += enthalpyDeltaJ / (cells * volume);
        }
        for (std::size_t cell : patch.Cells)
        {
            const CellState state = Solve(cell);
            m_Temperature[cell] = state.TemperatureK;
            m_MeltFraction[cell] = state.MeltFraction;
        }
        m_Diagnostics.CouplingMassKg += massKg;
        m_Diagnostics.CouplingEnergyJ += enthalpyDeltaJ + potentialJ;
        return potentialJ;
    }

    // ------------------------------------------------------------------ Diagnostics and views

    void GasField::UpdateDiagnostics()
    {
        const double volume = m_Cell * m_Cell * m_Cell;
        double mass = 0.0;
        double condensate = 0.0;
        double energy = 0.0;
        for (std::size_t cell = 0; cell < m_Count; ++cell)
        {
            for (std::size_t s = 0; s < m_Species.size(); ++s)
            {
                mass += m_Gas[s][cell] + m_Condensate[s][cell];
                condensate += m_Condensate[s][cell];
            }
            energy += m_Energy[cell];
        }
        double speed = 0.0;
        for (const auto* faces : {&m_U, &m_V, &m_W})
        {
            for (double velocity : *faces)
            {
                speed = (std::max)(speed, std::abs(velocity));
            }
        }
        auto& d = m_Diagnostics;
        d.MassKg = mass * volume;
        d.EnergyJ = energy * volume;
        d.CondensateKg = condensate * volume;
        d.MaximumSpeedMPerS = speed;
        d.MassErrorKg = d.MassKg - (m_InitialMass + d.BoundaryMassKg + d.SourceMassKg - d.PrecipitationMassKg + d.CouplingMassKg);
        d.EnergyErrorJ =
            d.EnergyJ - (m_InitialEnergy + d.BoundaryEnergyJ + d.SourceEnergyJ - d.PrecipitationEnergyJ + d.CouplingEnergyJ);
    }

    FieldSlice GasField::Slice(GasFieldView view, std::size_t species) const
    {
        FieldSlice slice;
        if (!Valid())
        {
            return slice;
        }
        static constexpr const char* names[] = {"温度", "圧力", "密度", "速さ", "相対湿度（水）", "凝縮物", "凝縮物の氷の割合", "化学種の質量分率"};
        static constexpr const char* units[] = {"°C", "hPa", "kg/m³", "m/s", "%", "g/m³", "", "%"};
        slice.Name = names[static_cast<int>(view)];
        slice.Unit = units[static_cast<int>(view)];
        if (view == GasFieldView::Species && species < m_Species.size())
        {
            slice.Name = m_Species[species].Definition->Id + " の質量分率";
        }
        slice.Width = m_Nx;
        slice.Height = m_Ny;
        slice.Values.resize(static_cast<std::size_t>(m_Nx) * m_Ny);
        const int z = m_Nz / 2;
        std::size_t water = m_Species.size();
        for (std::size_t s = 0; s < m_Species.size(); ++s)
        {
            if (m_Species[s].Definition->Id == "H2O")
            {
                water = s;
            }
        }
        for (int y = 0; y < m_Ny; ++y)
        {
            for (int x = 0; x < m_Nx; ++x)
            {
                const std::size_t cell = Index(x, y, z);
                double gas = 0.0, moles = 0.0, condensate = 0.0;
                for (std::size_t s = 0; s < m_Species.size(); ++s)
                {
                    gas += m_Gas[s][cell];
                    moles += m_Gas[s][cell] / m_Species[s].Definition->MolarMassKg;
                    condensate += m_Condensate[s][cell];
                }
                const double pressure = CellPressure(y);
                const double temperature = m_Temperature[cell];
                double value = 0.0;
                switch (view)
                {
                case GasFieldView::Temperature:
                    value = temperature - 273.15;
                    break;
                case GasFieldView::Pressure: {
                    const double density = moles > 0.0 ? pressure * (gas / moles) / (GasConstant * temperature) : 0.0;
                    value = (pressure + density * m_Pressure[cell]) / 100.0;
                    break;
                }
                case GasFieldView::Density:
                    value = (moles > 0.0 ? pressure * (gas / moles) / (GasConstant * temperature) : 0.0) + condensate;
                    break;
                case GasFieldView::Speed: {
                    const double u = 0.5 * (m_U[FaceX(x, y, z)] + m_U[FaceX(x + 1, y, z)]);
                    const double v = 0.5 * (m_V[FaceY(x, y, z)] + m_V[FaceY(x, y + 1, z)]);
                    const double w = 0.5 * (m_W[FaceZ(x, y, z)] + m_W[FaceZ(x, y, z + 1)]);
                    value = std::sqrt(u * u + v * v + w * w);
                    break;
                }
                case GasFieldView::RelativeHumidity:
                    if (water < m_Species.size() && moles > 0.0)
                    {
                        const double saturation = SaturationPressure(*m_Species[water].Definition, temperature);
                        const double partial = pressure * (m_Gas[water][cell] / m_Species[water].Definition->MolarMassKg) / moles;
                        value = saturation > 0.0 ? 100.0 * partial / saturation : 0.0;
                    }
                    break;
                case GasFieldView::Condensate:
                    value = condensate * 1000.0;
                    break;
                case GasFieldView::IceFraction:
                    value = condensate > 0.0 ? 1.0 - m_MeltFraction[cell] : 0.0;
                    break;
                case GasFieldView::Species:
                    value = species < m_Species.size() && gas > 0.0 ? 100.0 * m_Gas[species][cell] / gas : 0.0;
                    break;
                default:
                    break;
                }
                // Row 0 is drawn at the top, so the highest layer comes first.
                slice.Values[static_cast<std::size_t>(m_Ny - 1 - y) * m_Nx + x] = static_cast<float>(value);
            }
        }
        if (view == GasFieldView::IceFraction)
        {
            slice.FixedMinimum = 0.0f;
            slice.FixedMaximum = 1.0f;
        }
        return slice;
    }

    // Geometric-optics extinction of spheres (efficiency 2): σ = 3 ρ_c / (2 ρ_p r).
    void GasField::CondensateExtinction(std::vector<float>& values) const
    {
        values.assign(m_Count, 0.0f);
        for (std::size_t s = 0; s < m_Species.size(); ++s)
        {
            const auto& species = m_Species[s];
            if (!species.Condensable)
            {
                continue;
            }
            const double factor = 3.0 / (2.0 * species.CondensateDensityKgM3 * m_ParticleRadius);
            for (std::size_t cell = 0; cell < m_Count; ++cell)
            {
                values[cell] += static_cast<float>(factor * m_Condensate[s][cell]);
            }
        }
    }
}
