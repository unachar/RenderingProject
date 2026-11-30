#include "pch.h"

#include "substances.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <json/json.h>

namespace Science
{
    namespace
    {
        double ReadNumber(const Json::Value& row, const char* key)
        {
            const auto& value = row[key];
            return value.isNumeric() && std::isfinite(value.asDouble()) ? value.asDouble() : 0.0;
        }

        std::vector<SubstanceDefinition> ReadSubstances()
        {
            std::ifstream file("asset/Science/substances.json", std::ios::binary);
            Json::Value root;
            Json::CharReaderBuilder reader;
            if (!file || !Json::parseFromStream(reader, file, &root, nullptr) || !root.isArray())
            {
                return {};
            }

            std::vector<SubstanceDefinition> result;
            for (const auto& row : root)
            {
                if (!row.isObject() || !row["id"].isString())
                {
                    continue;
                }
                SubstanceDefinition substance;
                substance.Id = row["id"].asString();
                substance.MolarMassKg = ReadNumber(row, "molarMassKg");
                substance.MeltingK = ReadNumber(row, "meltingK");
                substance.BoilingK = ReadNumber(row, "boilingK");
                substance.FusionJPerKg = ReadNumber(row, "fusionJPerKg");
                substance.VaporizationJPerKg = ReadNumber(row, "vaporizationJPerKg");
                substance.TriplePointPa = ReadNumber(row, "triplePointPa");
                substance.Emissivity = ReadNumber(row, "emissivity");
                const auto& composition = row["composition"];
                if (composition.isObject())
                {
                    for (const auto& id : composition.getMemberNames())
                    {
                        const auto& fraction = composition[id];
                        if (fraction.isNumeric() && std::isfinite(fraction.asDouble()) && fraction.asDouble() > 0.0)
                        {
                            substance.Composition.push_back({id, fraction.asDouble()});
                        }
                    }
                }
                const std::array<const char*, 3> phases{"solid", "liquid", "gas"};
                for (std::size_t index = 0; index < phases.size(); ++index)
                {
                    const auto& data = row[phases[index]];
                    if (data.isObject())
                    {
                        substance.Phases[index] = {ReadNumber(data, "density"), ReadNumber(data, "specificHeat"),
                                                   ReadNumber(data, "conductivity"), ReadNumber(data, "expansion")};
                    }
                }
                if (!substance.Id.empty())
                {
                    result.push_back(std::move(substance));
                }
            }
            return result;
        }
    }

    const std::vector<SubstanceDefinition>& SubstanceDatabase::MatterPresets()
    {
        static const auto substances = ReadSubstances();
        return substances;
    }

    const SubstanceDefinition* SubstanceDatabase::FindMatterPreset(const std::string& id)
    {
        const auto& substances = MatterPresets();
        const auto found = std::find_if(substances.begin(), substances.end(), [&](const SubstanceDefinition& substance) {
            return substance.Id == id;
        });
        return found == substances.end() ? nullptr : &*found;
    }

    PhaseProperties EvaluateProperties(const SubstanceDefinition& substance, const MatterSettings& settings,
                                       MatterState phase, double temperatureK, double pressurePa)
    {
        PhaseProperties result = substance.Phases[static_cast<std::size_t>(phase)];
        if (phase == settings.InitialState)
        {
            result.DensityKgM3 = settings.DensityKgM3 > 0.0 ? settings.DensityKgM3 : result.DensityKgM3;
            result.SpecificHeatJPerKgK = settings.SpecificHeatJPerKgK > 0.0 ? settings.SpecificHeatJPerKgK : result.SpecificHeatJPerKgK;
            result.ConductivityWPerMK = settings.ConductivityWPerMK > 0.0 ? settings.ConductivityWPerMK : result.ConductivityWPerMK;
            result.ExpansionPerK = settings.ExpansionPerK != 0.0 ? settings.ExpansionPerK : result.ExpansionPerK;
        }
        if (phase == MatterState::Gas && substance.MolarMassKg > 0.0 &&
            (phase != settings.InitialState || settings.DensityKgM3 <= 0.0))
        {
            result.DensityKgM3 = pressurePa * substance.MolarMassKg / (8.314462618 * temperatureK);
        }
        else if (result.ExpansionPerK != 0.0)
        {
            const double expansion = phase == MatterState::Solid ? 3.0 * result.ExpansionPerK : result.ExpansionPerK;
            result.DensityKgM3 /= (std::max)(0.1, 1.0 + expansion * (temperatureK - 293.15));
        }
        return result;
    }
}
