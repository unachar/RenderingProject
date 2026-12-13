#pragma once
#include "unatypes.h"
#include "science/matter/mattersettings.h"
#include "science/matter/mattersimulation.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace Una
{
    // Matter::Sample の ABI は (温度[K], 液相質量比, 熱流[W], 有効フラグ)。
    // シミュレーションが所有するポインタや Species 配列は VM に持ち込まない。
    inline Value PackMatterSample(const Science::MatterSample* sample)
    {
        constexpr auto liquid = static_cast<std::size_t>(Science::MatterState::Liquid);
        constexpr double maxFloat = (std::numeric_limits<float>::max)();
        if (!sample || !std::isfinite(sample->MassKg) || sample->MassKg <= 0.0 ||
            !std::isfinite(sample->PhaseMassKg[liquid]) || !std::isfinite(sample->TemperatureK) ||
            sample->TemperatureK < 0.0 || sample->TemperatureK > maxFloat ||
            !std::isfinite(sample->HeatFlowW) || std::abs(sample->HeatFlowW) > maxFloat)
        {
            return Value::MakeFloat4(0.0f, 0.0f, 0.0f, 0.0f);
        }

        const double fraction = std::clamp(sample->PhaseMassKg[liquid] / sample->MassKg, 0.0, 1.0);
        return Value::MakeFloat4(static_cast<float>(sample->TemperatureK), static_cast<float>(fraction),
                                 static_cast<float>(sample->HeatFlowW), 1.0f);
    }
}
