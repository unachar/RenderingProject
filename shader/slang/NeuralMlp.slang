module NeuralMlp;
#include "NeuralModelLayout.h"

public struct MlpParameters : IDifferentiable
{
    public float values[NEURAL_PARAMETER_COUNT];
}

[Differentiable]
public float evaluate(MlpParameters parameters, float input)
{
    float output = parameters.values[3 * NEURAL_HIDDEN_WIDTH];
    [ForceUnroll]
    for (int neuron = 0; neuron < NEURAL_HIDDEN_WIDTH; ++neuron)
    {
        float linear = input * parameters.values[neuron] + parameters.values[NEURAL_HIDDEN_WIDTH + neuron];
        float hidden = max(linear, 0.05 * linear);
        output += hidden * parameters.values[2 * NEURAL_HIDDEN_WIDTH + neuron];
    }
    return output;
}

public float evaluateHalf(MlpParameters parameters, float input)
{
    half output = half(parameters.values[3 * NEURAL_HIDDEN_WIDTH]);
    [ForceUnroll]
    for (int neuron = 0; neuron < NEURAL_HIDDEN_WIDTH; ++neuron)
    {
        half linear = half(input) * half(parameters.values[neuron]) +
                      half(parameters.values[NEURAL_HIDDEN_WIDTH + neuron]);
        half hidden = max(linear, half(0.05) * linear);
        output += hidden * half(parameters.values[2 * NEURAL_HIDDEN_WIDTH + neuron]);
    }
    return float(output);
}
