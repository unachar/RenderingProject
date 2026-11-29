"""Fine-tune the Custom TSR neural assist (shader/hlsl/TsrNeuralAssist.hlsli) on engine captures.

The shipped weights were fitted to synthetic samples. This script refits them to frames the
engine actually renders, using records written by the capture harness (DX12_GI_TEST=6,
source/core/tsrneuralcapture.cpp):

  * reference: native resolution, 64 jitter phases averaged (64 spp) per static view
  * records:   for each output pixel that takes the assist branch at 50% / 67% input scale,
               the MLP features and every input of the final TSR blend

The loss is the squared error of the final blended luma against the reference after the
same Reinhard mapping the harness uses, so it optimises exactly what the harness measures.
The blend below mirrors TemporalUpscaleCS.hlsl:

  weight' = clamp(weight + 0.14 * (p.x - 0.5) * confidence, 0, historyLimit)
  sample' = lerp(temporalSample, current, 0.30 * p.y * (1 - sampleConfidence) * confidence)
  output  = max(lerp(sample', clippedHistory, weight'), 0)

Records hold the history produced by the base weights, so the fit is a one-frame
approximation. Re-run the harness with the new weights to measure the real effect.
Only the Python standard library is used.
"""

import argparse
import math
import random
import re
import struct
from pathlib import Path

RECORD_FLOATS = 26
LUMA = (0.2126, 0.7152, 0.0722)
HISTORY_STEP = 0.14
CURRENT_STEP = 0.30
HIDDEN = 3
FEATURES = 4
ADAM_BETA1, ADAM_BETA2, ADAM_EPSILON = 0.9, 0.999, 1e-8


class Record:
    __slots__ = ("scene", "view", "features", "motion", "confidence", "sample_confidence", "weight",
                 "temporal", "limit", "current", "history", "reference")


def read_records(path, scene_index):
    data = Path(path).read_bytes()
    count = len(data) // (4 * RECORD_FLOATS)
    values = struct.unpack(f"<{count * RECORD_FLOATS}f", data[:count * 4 * RECORD_FLOATS])
    records = []
    for i in range(count):
        v = values[i * RECORD_FLOATS:(i + 1) * RECORD_FLOATS]
        r = Record()
        r.scene, r.view = scene_index, int(v[1])
        r.features = v[5:9]
        r.motion, r.confidence, r.sample_confidence, r.weight = v[9:13]
        r.temporal, r.limit = v[13:16], v[16]
        r.current, r.history, r.reference = v[17:20], v[20:23], v[23:26]
        records.append(r)
    return records


def luma(rgb):
    return LUMA[0] * rgb[0] + LUMA[1] * rgb[1] + LUMA[2] * rgb[2]


def display(value):
    value = max(value, 0.0)
    return value / (1.0 + value)


# Parameters: per hidden unit j, 4 feature weights, 1 motion weight, 1 bias (6 each, 18 total),
# then per output k, 3 hidden weights and 1 bias (4 each, 8 total). 26 values in all.
def hidden_offset(j):
    return 6 * j


def output_offset(k):
    return 6 * HIDDEN + 4 * k


PARAMETER_COUNT = 6 * HIDDEN + 4 * 2


def parse_weights(path):
    """Reads the 26 constants of PredictTsrBlend in file order (same order as the parameters)."""
    text = Path(path).read_text(encoding="utf-8")
    body = text[text.index("PredictTsrBlend"):]
    # An operator in front of a constant ("- .140681 * motion", "+ .016351") is its sign.
    numbers = [float(value) * (-1.0 if sign == "-" else 1.0)
               for sign, value in re.findall(r"(?:([-+])\s*)?(\d*\.\d+)", body)]
    if len(numbers) != PARAMETER_COUNT:
        raise ValueError(f"{path}: expected {PARAMETER_COUNT} weights, found {len(numbers)}")
    return numbers


def forward(params, r):
    pre_hidden = []
    hidden = []
    for j in range(HIDDEN):
        o = hidden_offset(j)
        value = sum(r.features[i] * params[o + i] for i in range(FEATURES))
        value += r.motion * params[o + 4] + params[o + 5]
        pre_hidden.append(value)
        hidden.append(max(0.0, value))
    pre_out = []
    for k in range(2):
        o = output_offset(k)
        pre_out.append(sum(hidden[j] * params[o + j] for j in range(HIDDEN)) + params[o + 3])
    prediction = [min(max(x, 0.0), 1.0) for x in pre_out]
    return pre_hidden, hidden, pre_out, prediction


def blend(r, prediction):
    weight_raw = r.weight + HISTORY_STEP * (prediction[0] - 0.5) * r.confidence
    weight = min(max(weight_raw, 0.0), r.limit)
    mix = CURRENT_STEP * prediction[1] * (1.0 - r.sample_confidence) * r.confidence
    sample = [r.temporal[c] + (r.current[c] - r.temporal[c]) * mix for c in range(3)]
    output = [max(sample[c] + (r.history[c] - sample[c]) * weight, 0.0) for c in range(3)]
    return weight_raw, weight, mix, sample, output


def loss_and_gradient(params, r, with_gradient=True):
    pre_hidden, hidden, pre_out, prediction = forward(params, r)
    weight_raw, weight, mix, sample, output = blend(r, prediction)
    out_luma = luma(output)
    target = display(luma(r.reference))
    shown = display(out_luma)
    difference = shown - target
    loss = difference * difference
    if not with_gradient:
        return loss, None

    gradient = [0.0] * PARAMETER_COUNT
    # d loss / d out_luma through Reinhard (zero where the output was clamped at 0).
    d_luma = 2.0 * difference / (1.0 + out_luma) ** 2 if out_luma > 0.0 else 0.0
    d_output = [d_luma * LUMA[c] if output[c] > 0.0 else 0.0 for c in range(3)]
    # output = sample + (history - sample) * weight
    d_weight = sum(d_output[c] * (r.history[c] - sample[c]) for c in range(3))
    d_sample = [d_output[c] * (1.0 - weight) for c in range(3)]
    d_mix = sum(d_sample[c] * (r.current[c] - r.temporal[c]) for c in range(3))
    d_prediction = [0.0, 0.0]
    if 0.0 < weight_raw < r.limit:
        d_prediction[0] = d_weight * HISTORY_STEP * r.confidence
    d_prediction[1] = d_mix * CURRENT_STEP * (1.0 - r.sample_confidence) * r.confidence
    d_hidden = [0.0] * HIDDEN
    for k in range(2):
        if not 0.0 < pre_out[k] < 1.0:
            continue
        o = output_offset(k)
        for j in range(HIDDEN):
            gradient[o + j] += d_prediction[k] * hidden[j]
            d_hidden[j] += d_prediction[k] * params[o + j]
        gradient[o + 3] += d_prediction[k]
    for j in range(HIDDEN):
        if pre_hidden[j] <= 0.0:
            continue
        o = hidden_offset(j)
        for i in range(FEATURES):
            gradient[o + i] += d_hidden[j] * r.features[i]
        gradient[o + 4] += d_hidden[j] * r.motion
        gradient[o + 5] += d_hidden[j]
    return loss, gradient


def rmse(params, records):
    if not records:
        return float("nan")
    return math.sqrt(sum(loss_and_gradient(params, r, False)[0] for r in records) / len(records))


def rmse_without_assist(records):
    total = 0.0
    for r in records:
        output = [max(r.temporal[c] + (r.history[c] - r.temporal[c]) * r.weight, 0.0) for c in range(3)]
        total += (display(luma(output)) - display(luma(r.reference))) ** 2
    return math.sqrt(total / len(records))


def format_hlsli(params, source_note):
    def f(x):
        return f"{x:.6f}".replace("0.", ".", 1) if abs(x) < 1 else f"{x:.6f}"

    def signed(x):
        return f"- {f(abs(x))}" if x < 0 else f"+ {f(x)}"

    rows = []
    for j in range(HIDDEN):
        o = hidden_offset(j)
        w = ", ".join(f(params[o + i]) for i in range(FEATURES))
        rows.append(f"        dot(features, float4({w})) {signed(params[o + 4])} * motion {signed(params[o + 5])}")
    outs = []
    for k in range(2):
        o = output_offset(k)
        w = ", ".join(f(params[o + j]) for j in range(HIDDEN))
        outs.append(f"        dot(hidden, float3({w})) {signed(params[o + 3])}")
    hidden_block = ",\n".join(rows)
    output_block = ",\n".join(outs)
    return f"""#ifndef TSR_NEURAL_ASSIST_INCLUDED
#define TSR_NEURAL_ASSIST_INCLUDED

// The two heads estimate history confidence and the benefit of using the spatially
// reconstructed edge sample. {source_note}
// Regenerate with tools/tsr_neural_finetune.py.
float2 PredictTsrBlend(float4 features, float motion)
{{
    float3 hidden = max(0, float3(
{hidden_block}));
    return saturate(float2(
{output_block}));
}}

#endif
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("captures", nargs="+", help="capture directories containing records.bin")
    parser.add_argument("--weights", default="shader/hlsl/TsrNeuralAssist.hlsli")
    parser.add_argument("--output", required=True, help="hlsli file to write")
    parser.add_argument("--holdout-view", type=int, default=2, help="view index kept out of training")
    parser.add_argument("--steps", type=int, default=3000)
    parser.add_argument("--batch", type=int, default=512)
    parser.add_argument("--learning-rate", type=float, default=0.003)
    parser.add_argument("--anchor", type=float, default=1e-6,
                        help="L2 pull toward the base weights, keeps the fine-tune close to the shipped model")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--eval-every", type=int, default=250, help="steps between held-out evaluations")
    args = parser.parse_args()

    records = []
    for index, capture in enumerate(args.captures):
        loaded = read_records(Path(capture) / "records.bin", index)
        print(f"{capture}: {len(loaded)} records")
        records += loaded
    train = [r for r in records if r.view != args.holdout_view]
    held_out = [r for r in records if r.view == args.holdout_view]

    base = parse_weights(args.weights)
    params = base[:]
    print(f"train {len(train)} / held-out view {args.holdout_view}: {len(held_out)}")
    print(f"no assist   : train {rmse_without_assist(train):.6f}  held-out {rmse_without_assist(held_out):.6f}")
    print(f"base weights: train {rmse(base, train):.6f}  held-out {rmse(base, held_out):.6f}")

    rng = random.Random(args.seed)
    moment1 = [0.0] * PARAMETER_COUNT
    moment2 = [0.0] * PARAMETER_COUNT
    best = (rmse(base, held_out), base[:], 0)
    for step in range(1, args.steps + 1):
        batch = rng.sample(train, min(args.batch, len(train)))
        summed = [0.0] * PARAMETER_COUNT
        for r in batch:
            _, gradient = loss_and_gradient(params, r)
            for i in range(PARAMETER_COUNT):
                summed[i] += gradient[i]
        learning_rate = args.learning_rate * (0.1 + 0.9 * 0.5 * (1 + math.cos(math.pi * step / args.steps)))
        for i in range(PARAMETER_COUNT):
            g = summed[i] / len(batch) + 2.0 * args.anchor * (params[i] - base[i])
            moment1[i] = ADAM_BETA1 * moment1[i] + (1 - ADAM_BETA1) * g
            moment2[i] = ADAM_BETA2 * moment2[i] + (1 - ADAM_BETA2) * g * g
            m_hat = moment1[i] / (1 - ADAM_BETA1 ** step)
            v_hat = moment2[i] / (1 - ADAM_BETA2 ** step)
            params[i] -= learning_rate * m_hat / (math.sqrt(v_hat) + ADAM_EPSILON)
        if step % args.eval_every == 0 or step == args.steps:
            score = rmse(params, held_out)
            print(f"step {step:5d}: train {rmse(params, train):.6f}  held-out {score:.6f}")
            if score < best[0]:
                best = (score, params[:], step)

    score, chosen, step = best
    print(f"chosen step {step}: held-out {score:.6f} (base {rmse(base, held_out):.6f}, "
          f"no assist {rmse_without_assist(held_out):.6f})")
    if step == 0:
        print("fine-tuning did not improve the held-out view; writing the base weights unchanged")
    note = (f"Fine-tuned on engine captures ({', '.join(Path(c).name for c in args.captures)}) "
            f"against 64-spp native references.")
    Path(args.output).write_text(format_hlsli(chosen, note), encoding="utf-8", newline="\n")
    roundtrip = parse_weights(args.output)
    assert all(abs(a - b) < 1e-5 for a, b in zip(roundtrip, chosen)), "weight round trip failed"
    print(f"wrote {args.output}")


if __name__ == "__main__":
    main()
