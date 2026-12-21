"""Compare same-workload RenderBenchmark runs. Reports GPU timing, not image quality.

Use independently built, complete runtime directories on the same GPU/driver.
The native benchmark's metadata does not record driver version or all assets.
"""
import argparse
import csv
import hashlib
import json
import math
from pathlib import Path
import statistics

# Compare every required engine capability and replay setting, never only summary.json.
METADATA = """scenario fixed_step_seconds warmup samples dxr nrd requested_input_width
requested_input_height requested_output_width requested_output_height gpu_scope direct_lighting
gi_resampling lighting_workload dynamic_lights ray_telemetry_requested configuration vendor_id
device_id dedicated_video_bytes adapter_luid_high adapter_luid_low hardware_mesh_shaders
hardware_dxr11 hardware_sampler_feedback hardware_reserved_texture_tiles""".split()
WORKLOAD = """SceneSignature InputWidth InputHeight OutputWidth OutputHeight DirectLightingMode
LocalLights GiResamplingMode GiActive LightSamplesPerPixel LightSampleScale""".split()


def number(value, name, *, positive=False):
    try:
        result = float(value)
    except (ValueError, TypeError):
        raise ValueError(f"Invalid {name}: {value!r}") from None
    if not math.isfinite(result) or result < 0 or (positive and result == 0):
        raise ValueError(f"Invalid {name}: {value!r}")
    return result


def rows(path):
    with path.open(encoding="utf-8-sig", newline="") as stream:
        yield from csv.DictReader(stream)


def load_run(path):
    metadata = dict(line.split("=", 1) for line in
                    (path/"metadata.txt").read_text(encoding="utf-8-sig").splitlines() if line)
    replay = {key: metadata[key] for key in METADATA}
    summary = json.loads((path/"summary.json").read_text(encoding="utf-8-sig"))
    warmup, count = int(replay["warmup"]), int(replay["samples"])
    if (summary["complete"] is not True or count < 2 or warmup < 2 or
            summary["frames"] != count or summary["gpuSamples"] != count or
            replay["gpu_scope"] != "direct-frame-commands" or replay["configuration"] != "Release"):
        raise ValueError(f"{path}: expected a complete Release GPU benchmark")
    replay["fixedCamera"] = summary["fixedCamera"]
    replay["settings_sha256"] = hashlib.sha256((path/"settings.cfg").read_bytes()).hexdigest()
    dimensions = tuple(replay["requested_"+key] for key in
                       ("input_width","input_height","output_width","output_height"))
    samples = {}
    serials = {}
    for r in rows(path/"frames.csv"):
        serial, index = int(r["Serial"]), int(r["FrameIndex"])
        if (index in samples or serial in serials or not warmup <= index < warmup + count or
                r["GpuValid"] != "1" or tuple(r[k] for k in WORKLOAD[1:5]) != dimensions):
            raise ValueError(f"{path}: invalid or repeated frame {index}")
        samples[index] = (number(r["GpuMs"], "GpuMs", positive=True),
                          number(r["FrameMs"], "FrameMs", positive=True),
                          number(r["CpuFrameMs"], "CpuFrameMs"),
                          tuple(r[key] for key in WORKLOAD))
        serials[serial] = index
    if len(samples) != count:
        raise ValueError(f"{path}: missing measured frames")
    sorted_rows = [samples[i] for i in range(warmup,warmup+count)]
    for i,key in enumerate(("gpuMeanMs","frameMeanMs","cpuFrameMeanMs")):
        if not math.isclose(statistics.mean(r[i] for r in sorted_rows),
                            number(summary[key],key), rel_tol=1e-9, abs_tol=1e-9):
            raise ValueError(f"{path}: {key} does not match frames.csv")
    passes = {}
    for r in rows(path/"passes.csv"):
        serial, name = int(r["Serial"]), r["Name"]
        if serial not in serials or not name or serial in passes.setdefault(name,{}):
            raise ValueError(f"{path}: invalid or duplicated pass {name!r}, serial {serial}")
        valid = int(r["Events"]) > 0 and r["Events"] == r["ValidGpuEvents"] and int(r["DroppedGpuEvents"]) == 0
        value = r["GpuExclusiveMs"]
        passes[name][serial] = number(value,"GpuExclusiveMs") if valid and value not in ("null","") else None
    return replay, sorted_rows, passes


def describe(samples):
    values = sorted(r[0] for r in samples)
    # Nearest-rank percentiles are well-defined even for a short diagnostic.
    p95 = values[math.ceil(.95*len(values))-1]
    slow = values[-max(1,math.ceil(.01*len(values))):]
    return dict(mean_ms=statistics.mean(values), median_ms=statistics.median(values),
                p95_ms=p95, slowest_1pct_mean_ms=statistics.mean(slow),
                min_ms=values[0], max_ms=values[-1], samples=len(values))


def compare(baseline, candidate):
    a, old, old_passes = load_run(baseline)
    b, new, new_passes = load_run(candidate)
    if a != b:
        raise ValueError("Different hardware, replay, dimensions or saved settings: " +
                         ", ".join(k for k in a if a[k] != b[k]))
    if [r[3] for r in old] != [r[3] for r in new]:
        raise ValueError("Scene signatures or active lighting work differ across measured frames")
    left, right = describe(old), describe(new)
    passes = []
    for name in sorted(old_passes.keys() | new_passes.keys()):
        # A pass may disappear, appear, or run intermittently. Missing is not zero:
        # report coverage and omit the mean delta unless both cover every frame.
        def measure(values):
            covered = [v for v in values.values() if v is not None]
            return len(covered), statistics.mean(covered) if len(covered)==len(old) else None
        n0,m0=measure(old_passes.get(name,{}))
        n1,m1=measure(new_passes.get(name,{}))
        delta = m1-m0 if m0 is not None and m1 is not None else None
        passes.append(dict(name=name, baseline_valid_frames=n0, candidate_valid_frames=n1,
                           baseline_exclusive_mean_ms=m0, candidate_exclusive_mean_ms=m1,
                           exclusive_mean_delta_ms=delta))
    passes.sort(key=lambda p: (p["exclusive_mean_delta_ms"] is None,
                               p["exclusive_mean_delta_ms"] or 0,p["name"]))
    return dict(baseline=left,candidate=right,
                mean_reduction_ms=left["mean_ms"]-right["mean_ms"],
                mean_reduction_percent=100*(1-right["mean_ms"]/left["mean_ms"]),
                candidate_mean_at_or_below_5ms=right["mean_ms"]<=5,
                candidate_mean_at_or_below_3ms=right["mean_ms"]<=3,
                quality_verified=False, driver_and_assets_verified=False,
                gpu_scope=a["gpu_scope"], settings_sha256=a["settings_sha256"], passes=passes)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline",type=Path)
    parser.add_argument("candidate",type=Path)
    args=parser.parse_args()
    try:
        print(json.dumps(compare(args.baseline,args.candidate),indent=2,allow_nan=False))
    except (ValueError,KeyError,TypeError,OSError,csv.Error) as e:
        parser.error(str(e))


if __name__=="__main__":
    main()
