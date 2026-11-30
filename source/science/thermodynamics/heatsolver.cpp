#include "heatsolver.h"

#include "science/core/unitsystem.h"
#include "science/matter/substancedatabase.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Science
{
    namespace
    {
        // 水蒸気の空気中の拡散係数 D = 0.26e-4 m²/s（298 K, 1 atm, Incropera Table A.8）
        constexpr double VaporDiffusivity = 0.26e-4;
        // 陽解法の安定限界（Σ G Δt / C ≤ 1）に対する余裕
        constexpr double StabilitySafety = 0.9;

        constexpr int Offsets[6][3] = {{-1, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}};

        double VaporGasConstant()
        {
            return SubstanceDatabase::Get(SubstanceId::WaterVapor).SpecificGasConstant;
        }

        // 飽和水蒸気密度 [kg/m³]（液面上。氷面上の値は 0 °C 以下で 1 割ほど小さいが区別しない）
        double SaturationVaporDensity(double temperatureKelvin)
        {
            return SubstanceDatabase::SaturationVaporPressureOverLiquid(temperatureKelvin) /
                   (VaporGasConstant() * temperatureKelvin);
        }

        // 熱と物質移動の相似（Incropera Eq. 6.92）：h_m = h / (ρ c_p Le^(2/3))
        double MassTransferCoefficient(double convection)
        {
            const ScientificMaterial& air = MaterialDatabase::Get(MaterialId::Air);
            const double diffusivity = air.SolidConductivity / (air.DensityKilogramsPerCubicMeter * air.SolidSpecificHeat);
            const double lewis = diffusivity / VaporDiffusivity;
            return convection / (air.DensityKilogramsPerCubicMeter * air.SolidSpecificHeat * std::cbrt(lewis * lewis));
        }
    }

    HeatGrid::HeatGrid(int sizeX, int sizeY, int sizeZ, double cellMeters)
        : m_SizeX(sizeX), m_SizeY(sizeY), m_SizeZ(sizeZ), m_Cell(cellMeters)
    {
        const size_t count = static_cast<size_t>(sizeX) * sizeY * sizeZ;
        m_Material.assign(count, Empty);
        m_Enthalpy.assign(count, 0.0);
        m_Amount.assign(count, 0.0);
        m_Film.assign(count, 0.0);
        m_Heater.assign(count, 0.0);
        m_Temperature.assign(count, 0.0);
        m_Liquid.assign(count, 0.0);
        m_Conductivity.assign(count, 0.0);
        m_EnergyDelta.resize(count);
    }

    void HeatGrid::SetCell(int x, int y, int z, MaterialId material, double temperatureKelvin)
    {
        const size_t index = Index(x, y, z);
        m_Material[index] = static_cast<int8_t>(material);
        m_Amount[index] = 1.0;
        const ScientificMaterial& properties = MaterialDatabase::Get(material);
        // 融点ちょうどは固体として置く（液相率 0）。
        m_Enthalpy[index] = properties.VolumetricEnthalpy(temperatureKelvin, 0.0) * CellVolume();
        m_Temperature[index] = temperatureKelvin;
        m_Liquid[index] = properties.HasMelting() && temperatureKelvin > properties.MeltingPointKelvin ? 1.0 : 0.0;
    }

    void HeatGrid::SetHeater(int x, int y, int z, double watts)
    {
        m_Heater[Index(x, y, z)] = watts;
    }

    void HeatGrid::SetBoundary(int face, HeatBoundary boundary, double fixedKelvin)
    {
        m_Boundary[face] = boundary;
        m_FixedKelvin[face] = fixedKelvin;
    }

    void HeatGrid::BeginValidation()
    {
        m_Energy.Reset(TotalEnergy());
        m_Water.Reset(TotalWater());
        m_Time = 0.0;
        m_Evaporated = 0.0;
        m_Condensed = 0.0;
    }

    double HeatGrid::TotalEnergy() const
    {
        double total = 0.0;
        for (size_t index = 0; index < m_Enthalpy.size(); ++index)
        {
            if (m_Material[index] != Empty)
            {
                total += m_Enthalpy[index];
            }
        }
        return total;
    }

    double HeatGrid::TotalWater() const
    {
        double total = 0.0;
        const double water = MaterialDatabase::Get(MaterialId::Water).DensityKilogramsPerCubicMeter;
        for (size_t index = 0; index < m_Material.size(); ++index)
        {
            total += m_Film[index];
            if (m_Material[index] == static_cast<int8_t>(MaterialId::Water))
            {
                total += water * MaterialVolume(index);
            }
        }
        return total;
    }

    void HeatGrid::UpdateTemperatures()
    {
        for (size_t index = 0; index < m_Material.size(); ++index)
        {
            if (m_Material[index] == Empty)
            {
                continue;
            }
            const ScientificMaterial& material = MaterialOf(index);
            material.StateFromEnthalpy(m_Enthalpy[index] / MaterialVolume(index), m_Temperature[index], m_Liquid[index]);
            // 熱伝導率は液相率だけで決まるので、温度と一緒に求めておく（刻みの中で何度も読む）
            m_Conductivity[index] = material.Conductivity(m_Liquid[index]);
        }
    }

    double HeatGrid::StableTimeStep(const HeatEnvironment& environment) const
    {
        const double area = m_Cell * m_Cell;
        const double massTransfer = MassTransferCoefficient(environment.ConvectionCoefficient);
        double step = std::numeric_limits<double>::infinity();
        for (int z = 0; z < m_SizeZ; ++z)
        {
            for (int y = 0; y < m_SizeY; ++y)
            {
                for (int x = 0; x < m_SizeX; ++x)
                {
                    const size_t index = Index(x, y, z);
                    if (m_Material[index] == Empty)
                    {
                        continue;
                    }
                    const ScientificMaterial& material = MaterialOf(index);
                    const double conductivity = std::max(material.SolidConductivity, material.LiquidConductivity);
                    const double specificHeat = material.HasMelting()
                                                    ? std::min(material.SolidSpecificHeat, material.LiquidSpecificHeat)
                                                    : material.SolidSpecificHeat;
                    const double capacity = material.DensityKilogramsPerCubicMeter * specificHeat * MaterialVolume(index);
                    // 表面の熱伝達を温度について線形化した係数（放射 4εσT³、蒸発 h_m L dρ_v/dT）
                    const double temperature = std::max(m_Temperature[index], environment.AmbientKelvin);
                    double surface = environment.ConvectionCoefficient;
                    if (environment.Radiation)
                    {
                        surface += 4.0 * material.Emissivity * Units::StefanBoltzmann * std::pow(temperature, 3.0);
                    }
                    if (environment.Evaporation)
                    {
                        const double slope =
                            (SaturationVaporDensity(temperature + 0.5) - SaturationVaporDensity(temperature - 0.5));
                        surface += massTransfer * SubstanceDatabase::LatentHeatOfVaporization(temperature) * slope;
                    }
                    double conductance = 0.0;
                    for (int face = 0; face < 6; ++face)
                    {
                        const int nx = x + Offsets[face][0];
                        const int ny = y + Offsets[face][1];
                        const int nz = z + Offsets[face][2];
                        const bool inside = nx >= 0 && ny >= 0 && nz >= 0 && nx < m_SizeX && ny < m_SizeY && nz < m_SizeZ;
                        if (inside && m_Material[Index(nx, ny, nz)] != Empty)
                        {
                            conductance += conductivity * m_Cell; // k A / h の上限
                        }
                        else if (inside || m_Boundary[face] == HeatBoundary::Exposed)
                        {
                            conductance += surface * area;
                        }
                        else if (m_Boundary[face] == HeatBoundary::Fixed)
                        {
                            conductance += 2.0 * conductivity * m_Cell; // 半セル分の距離
                        }
                    }
                    if (conductance > 0.0)
                    {
                        step = std::min(step, StabilitySafety * capacity / conductance);
                    }
                }
            }
        }
        return step;
    }

    double HeatGrid::Advance(double seconds, const HeatEnvironment& environment, int maxSteps)
    {
        UpdateTemperatures();
        const double stable = StableTimeStep(environment);
        if (!std::isfinite(stable) || seconds <= 0.0)
        {
            m_Time += std::max(seconds, 0.0);
            return seconds;
        }
        const int steps = static_cast<int>(std::ceil(seconds / stable));
        const int taken = std::min(steps, maxSteps);
        const double timeStep = seconds / steps;
        // Step は終わりに温度を求め直すので、ループの後に改めて UpdateTemperatures を呼ぶ必要はない。
        for (int step = 0; step < taken; ++step)
        {
            Step(timeStep, environment);
        }
        m_Energy.Measure(TotalEnergy());
        m_Water.Measure(TotalWater());
        return timeStep * taken;
    }

    HeatGrid::SurfaceAir HeatGrid::MakeSurfaceAir(const HeatEnvironment& environment)
    {
        SurfaceAir air;
        air.VaporDensity = environment.RelativeHumidity * SaturationVaporDensity(environment.AmbientKelvin);
        air.MassTransfer = MassTransferCoefficient(environment.ConvectionCoefficient);
        return air;
    }

    void HeatGrid::ExposedFace(size_t index, bool facesUp, double timeStep, const HeatEnvironment& environment,
                               const SurfaceAir& air, std::vector<double>& delta)
    {
        const ScientificMaterial& material = MaterialOf(index);
        const double area = m_Cell * m_Cell;
        const double ambient = environment.AmbientKelvin;
        const bool isWater = m_Material[index] == static_cast<int8_t>(MaterialId::Water);
        const bool wet = isWater || m_Film[index] > 0.0;
        const double ambientVapor = air.VaporDensity;
        const double massTransfer = air.MassTransfer;
        // 表面温度 T_s での熱流束 [W/m²]（物体へ入る向きが正）。蒸発の潜熱は含めない（質量の出入りと一緒に扱う）。
        const auto sensibleFlux = [&](double surface) {
            double flux = environment.ConvectionCoefficient * (ambient - surface);
            if (environment.Radiation)
            {
                flux += material.Emissivity * Units::StefanBoltzmann *
                        (ambient * ambient * ambient * ambient - surface * surface * surface * surface);
                if (facesUp)
                {
                    flux += material.Emissivity * environment.SolarIrradiance; // 灰色体：吸収率 = 放射率
                }
            }
            return flux;
        };
        const auto latentFlux = [&](double surface) {
            const double vapor = SaturationVaporDensity(surface);
            if (!environment.Evaporation || (!wet && vapor >= ambientVapor))
            {
                return 0.0;
            }
            return -massTransfer * (vapor - ambientVapor) * SubstanceDatabase::LatentHeatOfVaporization(surface);
        };
        // セル中心と表面の間には半セル分の伝導抵抗がある。表面の熱収支 f(T_s) = (2k/h)(T_s − T) を
        // セル中心の温度で線形化した 1 回の Newton 法で T_s を求める（f' は数値微分）。
        const double center = m_Temperature[index];
        const double halfCell = 2.0 * m_Conductivity[index] / m_Cell;
        const auto totalFlux = [&](double surface) {
            return sensibleFlux(surface) + latentFlux(surface);
        };
        const double slope = (totalFlux(center + 0.25) - totalFlux(center - 0.25)) / 0.5;
        const double temperature = center + totalFlux(center) / (halfCell - std::min(slope, 0.0));

        double energy = sensibleFlux(temperature) * area * timeStep;
        if (environment.Evaporation)
        {
            const double surfaceVapor = SaturationVaporDensity(temperature);
            // 乾いた面では凝結（露）だけが起きる。
            if (wet || surfaceVapor < ambientVapor)
            {
                double mass = massTransfer * (surfaceVapor - ambientVapor) * area * timeStep;
                // 氷からの昇華は融解潜熱も必要（L_s = L_v + L_f）。
                const double latent = SubstanceDatabase::LatentHeatOfVaporization(temperature) +
                                      (isWater ? (1.0 - m_Liquid[index]) * material.LatentHeatOfFusion : 0.0);
                if (mass > 0.0)
                {
                    const double fromFilm = std::min(mass, m_Film[index]);
                    m_Film[index] -= fromFilm;
                    double fromBody = 0.0;
                    if (isWater)
                    {
                        const double bodyMass = material.DensityKilogramsPerCubicMeter * MaterialVolume(index);
                        fromBody = std::min(mass - fromFilm, bodyMass);
                        if (fromBody > 0.0)
                        {
                            // 抜けた水は自分のエンタルピーも持ち出す。
                            const double carried = m_Enthalpy[index] * (fromBody / bodyMass);
                            m_Enthalpy[index] -= carried;
                            m_Energy.AddOutflow(carried);
                            m_Amount[index] *= 1.0 - fromBody / bodyMass;
                        }
                    }
                    mass = fromFilm + fromBody;
                    m_Evaporated += mass;
                    m_Water.AddOutflow(mass);
                }
                else
                {
                    m_Film[index] -= mass;
                    m_Condensed -= mass;
                    m_Water.AddInflow(-mass);
                }
                energy -= mass * latent;
            }
        }
        delta[index] += energy;
        if (energy >= 0.0)
        {
            m_Energy.AddInflow(energy);
        }
        else
        {
            m_Energy.AddOutflow(-energy);
        }
    }

    void HeatGrid::Step(double timeStep, const HeatEnvironment& environment)
    {
        // 温度・液相率・熱伝導率は、呼び出し前に UpdateTemperatures で現在のエンタルピーから求めてある。
        const SurfaceAir air = MakeSurfaceAir(environment);
        auto& delta = m_EnergyDelta;
        std::fill(delta.begin(), delta.end(), 0.0);
        for (int z = 0; z < m_SizeZ; ++z)
        {
            for (int y = 0; y < m_SizeY; ++y)
            {
                for (int x = 0; x < m_SizeX; ++x)
                {
                    const size_t index = Index(x, y, z);
                    if (m_Material[index] == Empty)
                    {
                        continue;
                    }
                    const double conductivity = m_Conductivity[index];
                    if (m_Heater[index] != 0.0)
                    {
                        const double heat = m_Heater[index] * timeStep;
                        delta[index] += heat;
                        m_Energy.AddInflow(heat);
                    }
                    for (int face = 0; face < 6; ++face)
                    {
                        const int nx = x + Offsets[face][0];
                        const int ny = y + Offsets[face][1];
                        const int nz = z + Offsets[face][2];
                        const bool inside = nx >= 0 && ny >= 0 && nz >= 0 && nx < m_SizeX && ny < m_SizeY && nz < m_SizeZ;
                        if (inside)
                        {
                            const size_t neighbor = Index(nx, ny, nz);
                            if (m_Material[neighbor] == Empty)
                            {
                                ExposedFace(index, face == 3, timeStep, environment, air, delta);
                            }
                            else if (face % 2 == 1)
                            {
                                // 各面を 1 回だけ処理し、両側へ同じ量を逆符号で渡す（総量が厳密に保存される）。
                                const double other = m_Conductivity[neighbor];
                                const double conductance = m_Cell * 2.0 * conductivity * other / (conductivity + other);
                                const double heat = conductance * (m_Temperature[neighbor] - m_Temperature[index]) * timeStep;
                                delta[index] += heat;
                                delta[neighbor] -= heat;
                            }
                            continue;
                        }
                        switch (m_Boundary[face])
                        {
                            case HeatBoundary::Exposed:
                                ExposedFace(index, face == 3, timeStep, environment, air, delta);
                                break;
                            case HeatBoundary::Fixed:
                            {
                                const double heat =
                                    2.0 * conductivity * m_Cell * (m_FixedKelvin[face] - m_Temperature[index]) * timeStep;
                                delta[index] += heat;
                                if (heat >= 0.0)
                                {
                                    m_Energy.AddInflow(heat);
                                }
                                else
                                {
                                    m_Energy.AddOutflow(-heat);
                                }
                                break;
                            }
                            case HeatBoundary::Adiabatic:
                                break;
                        }
                    }
                }
            }
        }
        const double water = MaterialDatabase::Get(MaterialId::Water).DensityKilogramsPerCubicMeter;
        for (size_t index = 0; index < delta.size(); ++index)
        {
            if (m_Material[index] == Empty)
            {
                continue;
            }
            m_Enthalpy[index] += delta[index];
            // 蒸発しきった水のセルは空にする（残りのエンタルピーは誤差程度なので流出として記録する）。
            if (m_Material[index] == static_cast<int8_t>(MaterialId::Water) && m_Amount[index] < 1.0e-9)
            {
                m_Energy.AddOutflow(m_Enthalpy[index]);
                m_Water.AddOutflow(water * MaterialVolume(index));
                m_Material[index] = Empty;
                m_Enthalpy[index] = 0.0;
                m_Amount[index] = 0.0;
            }
        }
        m_Time += timeStep;
        UpdateTemperatures();
    }

    FieldSlice HeatGrid::TemperatureSlice(int sliceZ) const
    {
        FieldSlice slice{"温度", "°C", m_SizeX, m_SizeY};
        slice.Values.resize(static_cast<size_t>(m_SizeX) * m_SizeY);
        for (int y = 0; y < m_SizeY; ++y)
        {
            for (int x = 0; x < m_SizeX; ++x)
            {
                const size_t index = Index(x, y, sliceZ);
                // 画像の上を +y にするため、行を上下反転して格納する。
                slice.Values[static_cast<size_t>(m_SizeY - 1 - y) * m_SizeX + x] =
                    m_Material[index] == Empty ? std::numeric_limits<float>::quiet_NaN()
                                               : static_cast<float>(Units::KelvinToCelsius(m_Temperature[index]));
            }
        }
        return slice;
    }

    FieldSlice HeatGrid::LiquidSlice(int sliceZ) const
    {
        FieldSlice slice{"液相率", "", m_SizeX, m_SizeY};
        slice.FixedMinimum = 0.0f;
        slice.FixedMaximum = 1.0f;
        slice.Values.resize(static_cast<size_t>(m_SizeX) * m_SizeY);
        for (int y = 0; y < m_SizeY; ++y)
        {
            for (int x = 0; x < m_SizeX; ++x)
            {
                const size_t index = Index(x, y, sliceZ);
                slice.Values[static_cast<size_t>(m_SizeY - 1 - y) * m_SizeX + x] =
                    m_Material[index] == Empty ? std::numeric_limits<float>::quiet_NaN()
                                               : static_cast<float>(m_Liquid[index]);
            }
        }
        return slice;
    }

    FieldSlice HeatGrid::MoistureSlice(int sliceZ, bool condensation) const
    {
        FieldSlice slice{condensation ? "結露量" : "水の残存率", condensation ? "g/m²" : "", m_SizeX, m_SizeY};
        if (!condensation)
        {
            slice.FixedMaximum = 1.0f;
        }
        slice.Values.resize(static_cast<size_t>(m_SizeX) * m_SizeY);
        for (int y = 0; y < m_SizeY; ++y)
        {
            for (int x = 0; x < m_SizeX; ++x)
            {
                const size_t index = Index(x, y, sliceZ);
                const size_t pixel = static_cast<size_t>(m_SizeY - 1 - y) * m_SizeX + x;
                if (condensation)
                {
                    slice.Values[pixel] = static_cast<float>(m_Film[index] * 1000.0 / (m_Cell * m_Cell));
                }
                else if (m_Material[index] == static_cast<int8_t>(MaterialId::Water))
                {
                    slice.Values[pixel] = static_cast<float>(m_Amount[index]);
                }
            }
        }
        return slice;
    }

    // ---------------------------------------------------------------- 検証
    namespace
    {
        HeatEnvironment QuietEnvironment(double ambient, double convection)
        {
            HeatEnvironment environment;
            environment.AmbientKelvin = ambient;
            environment.ConvectionCoefficient = convection;
            environment.Radiation = false;
            environment.Evaporation = false;
            return environment;
        }

        // 1 次元の棒（x 方向）。−x 面だけを境界条件にし、ほかは断熱。
        HeatGrid MakeRod(int cells, double length, MaterialId material, double temperature, HeatBoundary inlet,
                         double fixedKelvin)
        {
            HeatGrid grid(cells, 1, 1, length / cells);
            for (int x = 0; x < cells; ++x)
            {
                grid.SetCell(x, 0, 0, material, temperature);
            }
            for (int face = 1; face < 6; ++face)
            {
                grid.SetBoundary(face, HeatBoundary::Adiabatic);
            }
            grid.SetBoundary(0, inlet, fixedKelvin);
            grid.BeginValidation();
            return grid;
        }

        double SolveStefanLambda(double stefan)
        {
            // λ e^{λ²} erf(λ) = St / √π を二分法で解く。
            double low = 0.0;
            double high = 2.0;
            for (int iteration = 0; iteration < 100; ++iteration)
            {
                const double middle = 0.5 * (low + high);
                const double value = middle * std::exp(middle * middle) * std::erf(middle) - stefan / std::sqrt(Units::Pi);
                (value > 0.0 ? high : low) = middle;
            }
            return 0.5 * (low + high);
        }
    }

    ValidationReport RunHeatValidation()
    {
        ValidationReport report;

        // 1. 対流境界の半無限固体：花崗岩、初期 20 °C、流体 80 °C、h = 200 W/(m²K)、1 時間後に表面から 5 cm の温度
        {
            const ScientificMaterial& granite = MaterialDatabase::Get(MaterialId::Granite);
            const double initial = 293.15;
            const double fluid = 353.15;
            const double convection = 200.0;
            const double time = 3600.0;
            const double depth = 0.05;
            const int cells = 200;
            const double length = 0.4; // 熱の浸透深さ √(αt) ≈ 4 cm に対して十分長い
            HeatGrid rod = MakeRod(cells, length, MaterialId::Granite, initial, HeatBoundary::Exposed, 0.0);
            const double advanced = rod.Advance(time, QuietEnvironment(fluid, convection), 1000000);
            const double h = length / cells;
            const int cell = static_cast<int>(depth / h - 0.5);
            const double x = (cell + 0.5) * h;
            const double alpha = granite.SolidConductivity / (granite.DensityKilogramsPerCubicMeter * granite.SolidSpecificHeat);
            const double k = granite.SolidConductivity;
            const double eta = x / (2.0 * std::sqrt(alpha * advanced));
            const double beta = convection * std::sqrt(alpha * advanced) / k;
            const double ratio = std::erfc(eta) - std::exp(convection * x / k + beta * beta) * std::erfc(eta + beta);
            const double expected = initial + (fluid - initial) * ratio;
            report.push_back({"半無限固体（対流境界）5 cm の温度", Units::KelvinToCelsius(rod.Temperature(cell, 0, 0)),
                              Units::KelvinToCelsius(expected), 0.05, "°C", "Incropera Eq. 5.60"});
        }

        // 2. 1 相 Stefan 問題：0 °C の氷の端面を 10 °C に保ち、2 時間後の融解前線の位置
        {
            const ScientificMaterial& water = MaterialDatabase::Get(MaterialId::Water);
            const double surface = water.MeltingPointKelvin + 10.0;
            const double time = 7200.0;
            const int cells = 200;
            const double length = 0.1;
            HeatGrid rod = MakeRod(cells, length, MaterialId::Water, water.MeltingPointKelvin, HeatBoundary::Fixed, surface);
            const double advanced = rod.Advance(time, QuietEnvironment(water.MeltingPointKelvin, 0.0), 1000000);
            double melted = 0.0;
            for (int x = 0; x < cells; ++x)
            {
                melted += rod.LiquidFraction(x, 0, 0) * (length / cells);
            }
            const double stefan = water.LiquidSpecificHeat * (surface - water.MeltingPointKelvin) / water.LatentHeatOfFusion;
            const double lambda = SolveStefanLambda(stefan);
            const double alpha = water.LiquidConductivity / (water.DensityKilogramsPerCubicMeter * water.LiquidSpecificHeat);
            const double expected = 2.0 * lambda * std::sqrt(alpha * advanced);
            report.push_back({"Stefan 問題 融解前線（2 時間）", melted * 1000.0, expected * 1000.0, expected * 1000.0 * 0.03,
                              "mm", "Neumann 解（Carslaw & Jaeger §11.2）"});
        }

        // 3. 放射冷却（集中熱容量）：鉄の 4 cm 立方体、600 K → 真空中で周囲 300 K、20 分後の温度
        {
            const ScientificMaterial& iron = MaterialDatabase::Get(MaterialId::Iron);
            const int cells = 4;
            const double size = 0.04;
            HeatGrid cube(cells, cells, cells, size / cells);
            for (int z = 0; z < cells; ++z)
            {
                for (int y = 0; y < cells; ++y)
                {
                    for (int x = 0; x < cells; ++x)
                    {
                        cube.SetCell(x, y, z, MaterialId::Iron, 600.0);
                    }
                }
            }
            for (int face = 0; face < 6; ++face)
            {
                cube.SetBoundary(face, HeatBoundary::Exposed);
            }
            cube.BeginValidation();
            HeatEnvironment vacuum = QuietEnvironment(300.0, 0.0);
            vacuum.Radiation = true;
            const double time = 1200.0;
            const double advanced = cube.Advance(time, vacuum, 1000000);
            double mean = 0.0;
            for (int z = 0; z < cells; ++z)
            {
                for (int y = 0; y < cells; ++y)
                {
                    for (int x = 0; x < cells; ++x)
                    {
                        mean += cube.Temperature(x, y, z);
                    }
                }
            }
            mean /= cells * cells * cells;
            // Eq. 5.18 の t(T) を二分法で逆に解く。
            const double ambient = 300.0;
            const double initial = 600.0;
            const double capacity = iron.DensityKilogramsPerCubicMeter * iron.SolidSpecificHeat * size * size * size;
            const double area = 6.0 * size * size;
            const auto timeAt = [&](double temperature) {
                const double scale = capacity / (4.0 * iron.Emissivity * area * Units::StefanBoltzmann * std::pow(ambient, 3.0));
                const auto term = [&](double value) {
                    return std::log(std::fabs((ambient + value) / (ambient - value))) + 2.0 * std::atan(value / ambient);
                };
                return scale * (term(temperature) - term(initial));
            };
            double low = ambient + 1e-6;
            double high = initial;
            for (int iteration = 0; iteration < 100; ++iteration)
            {
                const double middle = 0.5 * (low + high);
                (timeAt(middle) > advanced ? low : high) = middle;
            }
            report.push_back({"放射冷却（鉄 4 cm、20 分）", mean, 0.5 * (low + high), 0.5, "K", "Incropera Eq. 5.18"});
        }

        // 4. 3 次元：花崗岩の板の上の氷が、発熱・対流・放射・蒸発・凝結で融けるときの収支
        {
            const int size = 12;
            HeatGrid scene(size, size, size, 0.02);
            for (int z = 0; z < size; ++z)
            {
                for (int y = 0; y < size; ++y)
                {
                    for (int x = 0; x < size; ++x)
                    {
                        if (y < 3)
                        {
                            scene.SetCell(x, y, z, MaterialId::Granite, 298.15);
                        }
                        else if (y < 7 && x >= 4 && x < 8 && z >= 4 && z < 8)
                        {
                            scene.SetCell(x, y, z, MaterialId::Water, 268.15);
                        }
                    }
                }
            }
            scene.SetHeater(6, 0, 6, 50.0);
            scene.BeginValidation();
            HeatEnvironment environment;
            environment.AmbientKelvin = 298.15;
            environment.RelativeHumidity = 0.8;
            environment.SolarIrradiance = 600.0;
            scene.Advance(1800.0, environment, 1000000);
            report.push_back({"3D エネルギー収支の相対誤差", scene.Energy().RelativeResidual(), 0.0, 1.0e-9, "",
                              "有限体積法の面フラックス保存"});
            report.push_back({"3D 水の収支の相対誤差", scene.Water().RelativeResidual(), 0.0, 1.0e-9, "",
                              "蒸発・凝結の出入り"});
        }
        return report;
    }
}
