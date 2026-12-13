"""Compare two completed RenderBenchmark runs in the captured 8-bit RGB domain."""
import argparse
import csv
import json
import math
from pathlib import Path
import tempfile

import numpy as np
from PIL import Image


def load_run(path):
    metadata = dict(line.split("=", 1) for line in
                    (path / "metadata.txt").read_text(encoding="utf-8").splitlines() if line)
    summary = json.loads((path / "summary.json").read_text(encoding="utf-8"))
    warmup, samples = int(metadata["warmup"]), int(metadata["samples"])
    count = int(metadata.get("capture_frames", 1))
    if (summary["complete"] is not True or summary["frames"] != samples or
            samples < 2 or warmup < 2 or not 1 <= count <= 32):
        raise ValueError(f"{path}: incomplete or invalid benchmark")
    size = (int(metadata["requested_output_width"]), int(metadata["requested_output_height"]))
    # Query slots may finish out of order. Never infer the captured frame from the last CSV line.
    first = warmup + samples - 1
    seen = set()
    signature = None
    with (path / "frames.csv").open(newline="", encoding="utf-8") as stream:
        for row in csv.DictReader(stream):
            index = int(row["FrameIndex"])
            if (index in seen or not warmup <= index <= first or
                    (int(row["OutputWidth"]), int(row["OutputHeight"])) != size):
                raise ValueError(f"{path}: invalid timing row for frame {index}")
            seen.add(index)
            if index == first:
                signature = int(row["SceneSignature"])
    if len(seen) != samples:
        raise ValueError(f"{path}: missing measured frames")
    captures = [(first, signature, None)]
    if count > 1:
        with (path / "captures.csv").open(newline="", encoding="utf-8") as stream:
            captures = [(int(row["FrameIndex"]), int(row["SceneSignature"]), int(row["CameraTargetHash"]))
                        for row in csv.DictReader(stream)]
        if ([row[0] for row in captures] != list(range(first, first + count)) or
                captures[0][1] != signature):
            raise ValueError(f"{path}: invalid capture sequence")
    # Input resolution and tested renderer options can differ. Replay conditions must match.
    replay = {key: metadata[key] for key in ("scenario", "fixed_step_seconds", "warmup", "samples",
                                             "lighting_workload", "dynamic_lights")}
    replay["fixedCamera"] = summary["fixedCamera"]
    return size, captures, replay


def read_image(path, size):
    with Image.open(path) as image:
        if image.format != "PNG" or image.size != size or image.mode not in ("RGB", "RGBA"):
            raise ValueError(f"{path}: expected RGB(A) PNG of size {size}, got {image.mode} {image.size}")
        return np.asarray(image.convert("RGB"), dtype=np.int16)


def write_heat(path, delta):
    # Fixed scale across every frame and run: maximum absolute channel error, 8x per color ramp.
    value = np.abs(delta).max(axis=2) * 8
    heat = np.stack([np.clip(value - offset, 0, 255) for offset in (0, 255, 510)], axis=2)
    Image.fromarray(heat.astype(np.uint8)).save(path)


def mse(delta):
    return float(np.square(delta, dtype=np.float64).mean()) / (255 ** 2)


def compare(reference, candidate, output):
    size, captures, replay = load_run(reference)
    if load_run(candidate) != (size, captures, replay):
        raise ValueError("Output size, capture indices, scene/camera signatures or replay conditions differ")
    if output.exists():
        raise FileExistsError(f"{output} already exists; specify a new report directory")
    output.parent.mkdir(parents=True, exist_ok=True)
    rows = []
    total_mse = temporal_mse = 0.0
    previous = None
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        report = Path(temp) / "report"
        report.mkdir()
        for i, (frame, _, _) in enumerate(captures):
            filename = "final.png" if not i else f"capture-{i}.png"
            error = read_image(candidate / filename, size) - read_image(reference / filename, size)
            write_heat(report / f"heat-{i}.png", error)
            spatial = mse(error)
            total_mse += spatial
            row = {"frame": frame, "mae": float(np.abs(error).mean()) / 255,
                   "rmse": math.sqrt(spatial), "temporal_rmse": None}
            if previous is not None:
                # (B_t - B_prev) - (A_t - A_prev): common reference motion cancels.
                change = error - previous
                write_heat(report / f"temporal-{i}.png", change)
                temporal = mse(change)
                temporal_mse += temporal
                row["temporal_rmse"] = math.sqrt(temporal)
            rows.append(row)
            previous = error

        n = len(rows)
        rmse = math.sqrt(total_mse / n)
        result = {"reference": str(reference), "candidate": str(candidate),
                  "width": size[0], "height": size[1], "frames": n,
                  "mae": sum(row["mae"] for row in rows) / n,
                  "rmse": rmse, "psnr_db": -20 * math.log10(rmse) if rmse else None,
                  "temporal_rmse": math.sqrt(temporal_mse / (n - 1)) if n > 1 else None,
                  "per_frame": rows}
        (report / "metrics.json").write_text(json.dumps(result, indent=2, allow_nan=False) + "\n", encoding="utf-8")
        report.rename(output)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--output", type=Path, required=True, help="new directory for metrics.json and heat maps")
    args = parser.parse_args()
    try:
        metrics = compare(args.reference, args.candidate, args.output)
    except (ValueError, KeyError, TypeError, OSError, csv.Error) as error:
        parser.error(str(error))
    print(json.dumps({key: value for key, value in metrics.items() if key != "per_frame"}))
