#pragma once
#include "science/meteorology/rainshelter.h"

namespace WeatherShelter
{
    // Returned exposure modulates near-camera rain only. Wind is the direction air travels (m/s).
    float Update(State& state, double dtSeconds, double eyeX, double eyeY, double eyeZ,
                 double metersPerWorldUnit, double windXMps, double windZMps, std::uint64_t sceneEpoch);
}
