#pragma once

#include "materialstate.h"

#include <span>
#include <string_view>

namespace Science
{
    enum class MaterialId
    {
        Water, // 0 °C 以下は氷
        Iron,
        Copper,
        Aluminum,
        Granite,
        Concrete,
        Oak,
        SodaLimeGlass,
        Air,
        Count
    };

    // 熱と光の計算に使う巨視的な物性値。値は出典の 300 K（水は 273 K の氷と 300 K の水）の値で、温度依存は無視する。
    // 液相の値は融点を持つ物質だけが使う。融点・沸点を持たない（範囲外の）物質は 0 を入れる。
    struct ScientificMaterial
    {
        MaterialId Id;
        std::string_view Name;
        double DensityKilogramsPerCubicMeter;
        double SolidSpecificHeat;          // J/(kg·K)
        double SolidConductivity;          // W/(m·K)
        double LiquidSpecificHeat;         // J/(kg·K)
        double LiquidConductivity;         // W/(m·K)
        double MeltingPointKelvin;         // 0 なら相変化を扱わない
        double LatentHeatOfFusion;         // J/kg
        double Emissivity;                 // 全半球放射率（表面状態で大きく変わる代表値）
        double RefractiveIndex;            // 可視域（589 nm 付近）の屈折率。不透明な物質は 0
        std::string_view Source;

        bool HasMelting() const
        {
            return MeltingPointKelvin > 0.0 && LatentHeatOfFusion > 0.0;
        }

        // 単位体積あたりのエンタルピー [J/m³]。基準は融点の固体（融点のない物質は 273.15 K）。
        // 体積変化は無視し、密度は固相の値を使う（エンタルピー法の標準的な簡略化）。
        double VolumetricEnthalpy(double temperatureKelvin, double liquidFraction) const;
        // エンタルピーから温度と液相率を求める（VolumetricEnthalpy の逆関数）。
        void StateFromEnthalpy(double enthalpy, double& temperatureKelvin, double& liquidFraction) const;
        // 液相率に応じた熱伝導率
        double Conductivity(double liquidFraction) const;
    };

    class MaterialDatabase
    {
    public:
        static const ScientificMaterial& Get(MaterialId id);
        static std::span<const ScientificMaterial> All();
    };
}
