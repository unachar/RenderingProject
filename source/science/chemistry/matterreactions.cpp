#include "pch.h"

#include "matterreactions.h"
#include "science/matter/substances.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <json/json.h>

namespace Science
{
    namespace
    {
        double Number(const Json::Value& object, const char* key, double fallback = 0.0)
        {
            const auto& value = object[key];
            return value.isNumeric() && std::isfinite(value.asDouble()) ? value.asDouble() : fallback;
        }

        ReactionTerm ParseTerm(const Json::Value& row)
        {
            if (!row.isObject() || !row["species"].isString() || !row["phase"].isString())
            {
                return {};
            }
            const auto phase = row["phase"].asString();
            if (phase != "solid" && phase != "liquid" && phase != "gas")
            {
                return {};
            }
            const auto state = phase == "solid" ? MatterState::Solid :
                (phase == "liquid" ? MatterState::Liquid : MatterState::Gas);
            const auto* species = SubstanceDatabase::FindMatterPreset(row["species"].asString());
            const double coefficient = Number(row, "coefficient", 1.0);
            const double order = Number(row, "order", coefficient);
            if (!species || species->MolarMassKg <= 0.0 || coefficient <= 0.0 ||
                species->Phases[static_cast<std::size_t>(state)].SpecificHeatJPerKgK <= 0.0)
            {
                return {};
            }
            return {species, state, coefficient, order};
        }

        bool ParseSide(const Json::Value& data, std::vector<ReactionTerm>& terms)
        {
            if (!data.isArray())
            {
                return false;
            }
            for (const auto& item : data)
            {
                const ReactionTerm term = ParseTerm(item);
                if (!term.Species || std::any_of(terms.begin(), terms.end(), [&](const ReactionTerm& other) {
                    return other.Species == term.Species && other.Phase == term.Phase;
                }))
                {
                    return false;
                }
                terms.push_back(term);
            }
            return !terms.empty();
        }

        double MolarMass(const std::vector<ReactionTerm>& terms)
        {
            double mass = 0.0;
            for (const ReactionTerm& term : terms)
            {
                mass += term.Coefficient * term.Species->MolarMassKg;
            }
            return mass;
        }

        ArrheniusRate ParseRate(const Json::Value& row)
        {
            if (!row.isObject())
            {
                return {};
            }
            return {Number(row, "preExponential"), Number(row, "temperatureExponent"), Number(row, "activationEnergyJPerMole")};
        }

        std::vector<MatterReaction> Load()
        {
            std::ifstream file("asset/Science/reactions.json", std::ios::binary);
            Json::Value root;
            Json::CharReaderBuilder reader;
            if (!file || !Json::parseFromStream(reader, file, &root, nullptr) || !root.isArray())
            {
                return {};
            }
            std::vector<MatterReaction> result;
            for (const auto& row : root)
            {
                if (!row.isObject())
                {
                    continue;
                }
                MatterReaction reaction;
                if (!ParseSide(row["reactants"], reaction.Reactants) || !ParseSide(row["products"], reaction.Products))
                {
                    continue;
                }
                const double reactantMass = MolarMass(reaction.Reactants);
                const double productMass = MolarMass(reaction.Products);
                if (std::abs(reactantMass - productMass) > reactantMass * 1e-4)
                {
                    continue;
                }
                reaction.Forward = ParseRate(row["forward"]);
                reaction.Reverse = ParseRate(row["reverse"]);
                reaction.HeatJPerMole = Number(row, "heatJPerMole");
                reaction.MinimumTemperatureK = Number(row, "minimumTemperatureK");
                reaction.MinimumPressurePa = Number(row, "minimumPressurePa");
                reaction.PressureExponent = Number(row, "pressureExponent");
                if (row.isMember("catalyst"))
                {
                    reaction.Catalyst = ParseTerm(row["catalyst"]);
                    if (!reaction.Catalyst.Species)
                    {
                        continue;
                    }
                }
                if (reaction.Forward.PreExponential > 0.0)
                {
                    result.push_back(std::move(reaction));
                }
            }
            return result;
        }
    }

    const std::vector<MatterReaction>& MatterReactions()
    {
        static const auto reactions = Load();
        return reactions;
    }
}
