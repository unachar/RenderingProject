#pragma once
#include "niagara.h"

namespace Niagara
{
    // Emits a scoped block for the GPU simulation kernel. The caller supplies
    // Particle p, Time, Dt, t and StructuredBuffer<float4> NiagaraParameters at t0.
    // Parameter indices follow System.Parameters. SizeInitialSeed.w stores raw uint32 particle ID bits.
    bool GenerateGPUGraph(const Module& module, const System& system, std::string& hlsl, std::string& diagnostic);

    // The whole compute shader for one emitter's Particle Update (entry point CS). Empty on failure.
    // Module values are read from NiagaraParameters after System.Parameters, two float4 per module.
    std::string GenerateGPUShader(const System& system, const Emitter& emitter, std::string& diagnostic);
}
