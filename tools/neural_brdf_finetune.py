"""Fine-tune the Neural BRDF GGX checkpoint (Save/Neural/ggx.nmodel) for this engine.

The base model was trained on inputs drawn as u^2 over [0, 1], which has no relation to
where the engine's specular energy actually is. This script continues training from the
saved weights and Adam moments, but draws training inputs the way the engine sees them:

  * roughness: the values used by asset/Material/*.material, mixed with a uniform range
    for textured and graph-driven materials, clamped to [0.04, 1] like SurfaceLighting.hlsli
  * half vectors: GGX importance sampling (pdf = D(h) * cos(theta_h)), so samples land
    where EvaluatePbrDirectLight produces specular energy
  * a share of the original u^2 distribution is replayed so rarely seen inputs do not drift

The network, the activation, the loss, the per-parameter gradient clip, the RTXNS Adam
update and the weight clamp mirror shader/slang/NeuralMlp.slang and NeuralBrdf.slang.
Only the Python standard library is used. The output keeps the existing file format so
the editor's Load checkpoint accepts it.
"""

import argparse
import json
import math
import random
import struct
from pathlib import Path

HIDDEN_WIDTH = 8
PARAMETER_COUNT = 3 * HIDDEN_WIDTH + 1
STEP_INDEX = 3 * PARAMETER_COUNT
TRAIN_LOSS_INDEX = STEP_INDEX + 1
VALIDATION_LOSS_INDEX = STEP_INDEX + 2
INVALID_INDEX = STEP_INDEX + 3
STATE_WORDS = STEP_INDEX + 4

BATCH_SIZE = 64
LEAKY_SLOPE = 0.05
RATIO_RANGE = 12.0          # NeuralBrdf.slang only runs the network for ratio <= 12
ROUGHNESS_MIN = 0.04        # SurfaceLighting.hlsli clamp(roughness, 0.04, 1.0)
WEIGHT_LIMIT = 16.0
ADAM_BETA1 = 0.9
ADAM_BETA2 = 0.999
ADAM_EPSILON = 1e-8

# Roughness values found in asset/Material/*.material (count of materials using each).
ENGINE_MATERIAL_ROUGHNESS = {0.18: 1, 0.5: 10, 1.0: 1}
UNIFORM_ROUGHNESS_SHARE = 0.4   # textured / graph roughness is not a constant
REPLAY_SHARE = 0.2              # share of samples from the base model's u^2 distribution


def to_f32(value):
    return struct.unpack("<f", struct.pack("<f", value))[0]


def bits_to_float(bits):
    return struct.unpack("<f", struct.pack("<I", bits))[0]


def float_to_bits(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def teacher(network_input):
    """log2(1 + 2^-ratio): the correction from max(termA, termB) to termA + termB."""
    return math.log2(1.0 + 2.0 ** (-RATIO_RANGE * network_input))


def evaluate(weights, network_input):
    output = weights[3 * HIDDEN_WIDTH]
    for neuron in range(HIDDEN_WIDTH):
        linear = network_input * weights[neuron] + weights[HIDDEN_WIDTH + neuron]
        hidden = max(linear, LEAKY_SLOPE * linear)
        output += hidden * weights[2 * HIDDEN_WIDTH + neuron]
    return output


def squared_error_gradient(weights, network_input, target):
    """Returns (loss, d loss / d weights) for one sample, same graph as squaredError."""
    linears = [network_input * weights[n] + weights[HIDDEN_WIDTH + n] for n in range(HIDDEN_WIDTH)]
    hiddens = [max(x, LEAKY_SLOPE * x) for x in linears]
    output = weights[3 * HIDDEN_WIDTH] + sum(
        hiddens[n] * weights[2 * HIDDEN_WIDTH + n] for n in range(HIDDEN_WIDTH))
    difference = output - target
    d_output = 2.0 * difference

    gradient = [0.0] * PARAMETER_COUNT
    gradient[3 * HIDDEN_WIDTH] = d_output
    for n in range(HIDDEN_WIDTH):
        gradient[2 * HIDDEN_WIDTH + n] = d_output * hiddens[n]
        activation_slope = 1.0 if linears[n] >= LEAKY_SLOPE * linears[n] else LEAKY_SLOPE
        d_linear = d_output * weights[2 * HIDDEN_WIDTH + n] * activation_slope
        gradient[n] = d_linear * network_input
        gradient[HIDDEN_WIDTH + n] = d_linear
    return difference * difference, gradient


def sample_roughness(rng):
    if rng.random() < UNIFORM_ROUGHNESS_SHARE:
        roughness = rng.uniform(ROUGHNESS_MIN, 1.0)
    else:
        values = list(ENGINE_MATERIAL_ROUGHNESS)
        roughness = rng.choices(values, weights=[ENGINE_MATERIAL_ROUGHNESS[v] for v in values])[0]
    return min(max(roughness, ROUGHNESS_MIN), 1.0)


def network_input_from_terms(term_a, term_b):
    """Same input as NeuralBrdf.slang shade(): |log2 termA - log2 termB| / 12, or None."""
    ratio = abs(math.log2(max(term_a, 1e-16)) - math.log2(max(term_b, 1e-16)))
    if ratio > RATIO_RANGE:
        return None
    return ratio / RATIO_RANGE


def sample_engine_input(rng):
    """Draws a half vector by GGX importance sampling at an engine roughness."""
    while True:
        roughness = sample_roughness(rng)
        alpha_squared = (roughness * roughness) ** 2
        xi = rng.random()
        cos_squared = (1.0 - xi) / (1.0 + xi * (alpha_squared - 1.0))
        term_a = 1.0 - cos_squared
        term_b = cos_squared * alpha_squared
        network_input = network_input_from_terms(term_a, term_b)
        if network_input is not None:
            return network_input


def sample_replay_input(rng):
    return rng.random() ** 2


def sample_training_input(rng):
    if rng.random() < REPLAY_SHARE:
        return sample_replay_input(rng)
    return sample_engine_input(rng)


def mean_squared_error(weights, inputs):
    return sum((evaluate(weights, x) - teacher(x)) ** 2 for x in inputs) / len(inputs)


def distribution_relative_error(weights, inputs):
    """Relative error of the GGX D term, after the same saturate() the shader applies.

    D is proportional to 1 / denominator^2, so a log2 error e gives D * 2^(-2e).
    """
    errors = []
    for x in inputs:
        prediction = min(max(evaluate(weights, x), 0.0), 1.0)
        errors.append(abs(2.0 ** (-2.0 * (prediction - teacher(x))) - 1.0))
    return sum(errors) / len(errors), max(errors)


def load_checkpoint(path):
    asset = json.loads(Path(path).read_text(encoding="utf-8"))
    state = asset["state"]
    if len(state) != STATE_WORDS or state[INVALID_INDEX] != 0:
        raise ValueError(f"{path}: unexpected or invalid model state")
    return asset, state


def report(label, weights, engine_set, replay_set):
    engine_mean, engine_max = distribution_relative_error(weights, engine_set)
    replay_mean, replay_max = distribution_relative_error(weights, replay_set)
    print(f"{label}:")
    print(f"  engine-distribution MSE {mean_squared_error(weights, engine_set):.8f}  "
          f"D rel. error mean {engine_mean * 100:.3f}% max {engine_max * 100:.3f}%")
    print(f"  base u^2 distribution  MSE {mean_squared_error(weights, replay_set):.8f}  "
          f"D rel. error mean {replay_mean * 100:.3f}% max {replay_max * 100:.3f}%")
    return engine_mean, engine_max, replay_mean, replay_max


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--input", default="Save/Neural/ggx.nmodel")
    parser.add_argument("--output", required=True)
    parser.add_argument("--steps", type=int, default=60000)
    parser.add_argument("--learning-rate", type=float, default=0.003)
    parser.add_argument("--decay-fraction", type=float, default=0.25,
                        help="final share of steps over which the learning rate falls linearly to 10%%")
    parser.add_argument("--seed", type=int, default=0x5eed)
    args = parser.parse_args()

    asset, state = load_checkpoint(args.input)
    weights = [bits_to_float(state[i]) for i in range(PARAMETER_COUNT)]
    moment1 = [bits_to_float(state[PARAMETER_COUNT + i]) for i in range(PARAMETER_COUNT)]
    moment2 = [bits_to_float(state[2 * PARAMETER_COUNT + i]) for i in range(PARAMETER_COUNT)]
    step = state[STEP_INDEX]

    evaluation_rng = random.Random(args.seed ^ 0xA5A5)
    engine_set = [sample_engine_input(evaluation_rng) for _ in range(20000)]
    replay_set = [sample_replay_input(evaluation_rng) for _ in range(20000)]
    validation_set = [sample_engine_input(evaluation_rng) for _ in range(BATCH_SIZE)]
    before = report(f"base model (step {step})", weights, engine_set, replay_set)

    rng = random.Random(args.seed)
    decay_start = int(args.steps * (1.0 - args.decay_fraction))
    for local_step in range(args.steps):
        step += 1
        # Lower the rate at the end so the saved weights are not one noisy batch away from the optimum.
        learning_rate = args.learning_rate
        if local_step >= decay_start and args.steps > decay_start:
            progress = (local_step - decay_start) / (args.steps - decay_start)
            learning_rate *= 1.0 - 0.9 * progress
        batch = [sample_training_input(rng) for _ in range(BATCH_SIZE)]
        summed = [0.0] * PARAMETER_COUNT
        batch_loss = 0.0
        for x in batch:
            loss, gradient = squared_error_gradient(weights, x, teacher(x))
            batch_loss += loss
            for i in range(PARAMETER_COUNT):
                summed[i] += gradient[i]

        bias_correction1 = 1.0 - ADAM_BETA1 ** step
        bias_correction2 = 1.0 - ADAM_BETA2 ** step
        for i in range(PARAMETER_COUNT):
            gradient = min(max(summed[i] / BATCH_SIZE, -1.0), 1.0)
            moment1[i] = to_f32(moment1[i] * ADAM_BETA1 + gradient * (1.0 - ADAM_BETA1))
            moment2[i] = to_f32(moment2[i] * ADAM_BETA2 + gradient * gradient * (1.0 - ADAM_BETA2))
            denominator = math.sqrt(moment2[i]) / math.sqrt(bias_correction2) + ADAM_EPSILON
            updated = weights[i] - moment1[i] / denominator * (learning_rate / bias_correction1)
            weights[i] = to_f32(min(max(updated, -WEIGHT_LIMIT), WEIGHT_LIMIT))
        train_loss = batch_loss / BATCH_SIZE

    after = report(f"fine-tuned model (step {step})", weights, engine_set, replay_set)
    if not all(math.isfinite(w) for w in weights + moment1 + moment2):
        raise RuntimeError("non-finite weights after fine-tuning")

    validation_loss = mean_squared_error(weights, validation_set)
    new_state = ([float_to_bits(w) for w in weights] + [float_to_bits(m) for m in moment1] +
                 [float_to_bits(m) for m in moment2] +
                 [step, float_to_bits(train_loss), float_to_bits(validation_loss), 0])
    asset["state"] = new_state
    asset["step"] = step
    asset["learningRate"] = args.learning_rate
    asset["trainingDataVersion"] = 2
    Path(args.output).write_text(json.dumps(asset, indent="\t", sort_keys=True) + "\n", encoding="utf-8")
    print(f"wrote {args.output}")
    print(f"engine D mean error {before[0] * 100:.3f}% -> {after[0] * 100:.3f}%, "
          f"max {before[1] * 100:.3f}% -> {after[1] * 100:.3f}%")


if __name__ == "__main__":
    main()
