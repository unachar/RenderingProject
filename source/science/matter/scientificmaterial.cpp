#include "scientificmaterial.h"

#include "science/core/unitsystem.h"

#include <algorithm>
#include <array>

namespace Science
{
    namespace
    {
        // 金属・岩石・木材・ガラス・空気：Incropera et al., "Fundamentals of Heat and Mass Transfer" 6th ed.,
        // Table A.1（金属, 300 K）、A.3（非金属, 300 K）、A.4（空気, 300 K）。融点・融解潜熱は CRC Handbook。
        // 水：氷は 273 K（Incropera Table A.3）、液体は 300 K（Table A.6）、融解潜熱は CRC（333.6 kJ/kg）。
        // 放射率は Incropera Table A.11 の代表値。屈折率は 589 nm の代表値（CRC）。
        constexpr std::array<ScientificMaterial, static_cast<size_t>(MaterialId::Count)> kMaterials = {{
            {MaterialId::Water, "水・氷", 920.0, 2040.0, 1.88, 4179.0, 0.613, 273.15, 333.6e3, 0.96, 1.333,
             "Incropera Table A.3 / A.6, CRC"},
            {MaterialId::Iron, "鉄（純鉄）", 7870.0, 447.0, 80.2, 0.0, 0.0, 0.0, 0.0, 0.61, 0.0,
             "Incropera Table A.1（放射率は酸化面）"},
            {MaterialId::Copper, "銅", 8933.0, 385.0, 401.0, 0.0, 0.0, 0.0, 0.0, 0.03, 0.0,
             "Incropera Table A.1（放射率は研磨面）"},
            {MaterialId::Aluminum, "アルミニウム", 2702.0, 903.0, 237.0, 0.0, 0.0, 0.0, 0.0, 0.09, 0.0,
             "Incropera Table A.1（放射率は研磨面）"},
            {MaterialId::Granite, "花崗岩", 2630.0, 775.0, 2.79, 0.0, 0.0, 0.0, 0.0, 0.90, 0.0,
             "Incropera Table A.3（Barre 花崗岩、放射率は岩石の代表値）"},
            {MaterialId::Concrete, "コンクリート", 2300.0, 880.0, 1.4, 0.0, 0.0, 0.0, 0.0, 0.90, 0.0,
             "Incropera Table A.3（砕石混合）"},
            {MaterialId::Oak, "オーク材（繊維直交）", 545.0, 2385.0, 0.17, 0.0, 0.0, 0.0, 0.0, 0.90, 0.0,
             "Incropera Table A.3"},
            {MaterialId::SodaLimeGlass, "ソーダ石灰ガラス", 2500.0, 750.0, 1.4, 0.0, 0.0, 0.0, 0.0, 0.92, 1.52,
             "Incropera Table A.3（板ガラス）"},
            {MaterialId::Air, "空気", 1.1614, 1007.0, 0.0263, 0.0, 0.0, 0.0, 0.0, 0.0, 1.000277,
             "Incropera Table A.4（300 K, 1 atm）"},
        }};
    }

    double ScientificMaterial::VolumetricEnthalpy(double temperatureKelvin, double liquidFraction) const
    {
        const double rho = DensityKilogramsPerCubicMeter;
        if (!HasMelting())
        {
            return rho * SolidSpecificHeat * (temperatureKelvin - Units::KelvinOffset);
        }
        if (temperatureKelvin < MeltingPointKelvin)
        {
            return rho * SolidSpecificHeat * (temperatureKelvin - MeltingPointKelvin);
        }
        if (temperatureKelvin > MeltingPointKelvin)
        {
            return rho * (LatentHeatOfFusion + LiquidSpecificHeat * (temperatureKelvin - MeltingPointKelvin));
        }
        return rho * LatentHeatOfFusion * std::clamp(liquidFraction, 0.0, 1.0);
    }

    void ScientificMaterial::StateFromEnthalpy(double enthalpy, double& temperatureKelvin,
                                               double& liquidFraction) const
    {
        const double rho = DensityKilogramsPerCubicMeter;
        if (!HasMelting())
        {
            temperatureKelvin = Units::KelvinOffset + enthalpy / (rho * SolidSpecificHeat);
            liquidFraction = 0.0;
            return;
        }
        const double latent = rho * LatentHeatOfFusion;
        if (enthalpy < 0.0)
        {
            temperatureKelvin = MeltingPointKelvin + enthalpy / (rho * SolidSpecificHeat);
            liquidFraction = 0.0;
        }
        else if (enthalpy > latent)
        {
            temperatureKelvin = MeltingPointKelvin + (enthalpy - latent) / (rho * LiquidSpecificHeat);
            liquidFraction = 1.0;
        }
        else
        {
            temperatureKelvin = MeltingPointKelvin;
            liquidFraction = enthalpy / latent;
        }
    }

    double ScientificMaterial::Conductivity(double liquidFraction) const
    {
        if (!HasMelting())
        {
            return SolidConductivity;
        }
        const double fraction = std::clamp(liquidFraction, 0.0, 1.0);
        return SolidConductivity + (LiquidConductivity - SolidConductivity) * fraction;
    }

    const ScientificMaterial& MaterialDatabase::Get(MaterialId id)
    {
        return kMaterials[static_cast<size_t>(id)];
    }

    std::span<const ScientificMaterial> MaterialDatabase::All()
    {
        return kMaterials;
    }
}
