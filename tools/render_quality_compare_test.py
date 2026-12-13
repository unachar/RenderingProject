"""Synthetic scene PNGs and benchmark metadata; no GPU required."""
import json
import tempfile
import unittest
from pathlib import Path

from PIL import Image

from render_quality_compare import compare


class CompareTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.out = self.root / "report"

    def run_dir(self, name, values, signature=44, target=99, complete=True):
        path = self.root / name
        path.mkdir()
        meta = ("scenario=scene\nfixed_step_seconds=0.016\nwarmup=2\nsamples=2\n"
                "requested_output_width=4\nrequested_output_height=2\n"
                "lighting_workload=saved\ndynamic_lights=0\n")
        # GPU timing rows are not guaranteed to be ordered by frame.
        (path / "frames.csv").write_text(
            f"FrameIndex,SceneSignature,OutputWidth,OutputHeight\n3,{signature},4,2\n2,42,4,2\n")
        if len(values) > 1:
            meta += f"capture_frames={len(values)}\n"
            (path / "captures.csv").write_text(
                "FrameIndex,SceneSignature,CameraTargetHash\n" +
                "".join(f"{3 + i},{signature + i},{target}\n" for i in range(len(values))))
        (path / "metadata.txt").write_text(meta)
        (path / "summary.json").write_text(json.dumps(
            dict(complete=complete, fixedCamera=False, frames=2)))
        for i, value in enumerate(values):
            image = Image.new("RGB", (4, 2), (value,) * 3)
            image.save(path / ("final.png" if not i else f"capture-{i}.png"))
        return path

    def test_legacy_identical(self):
        path = self.run_dir("a", [64])
        result = compare(path, path, self.out)
        self.assertEqual(result["rmse"], 0)
        self.assertIsNone(result["psnr_db"])
        self.assertIsNone(result["temporal_rmse"])
        with Image.open(self.out / "heat-0.png") as heat:
            self.assertIsNone(heat.getbbox())

    def test_motion_and_flicker(self):
        a = self.run_dir("a", [30, 60, 90])
        b = self.run_dir("b", [40, 50, 100])
        result = compare(a, b, self.out)
        self.assertAlmostEqual(result["mae"], 10 / 255)
        self.assertAlmostEqual(result["rmse"], 10 / 255)
        self.assertAlmostEqual(result["psnr_db"], 28.13080361)
        self.assertAlmostEqual(result["temporal_rmse"], 20 / 255)
        self.assertEqual(json.loads((self.out / "metrics.json").read_text()), result)
        with Image.open(self.out / "heat-1.png") as heat:
            self.assertIsNotNone(heat.getbbox())

    def test_constant_bias_is_not_flicker(self):
        a = self.run_dir("a", [30, 60])
        b = self.run_dir("b", [20, 50])
        self.assertEqual(compare(a, b, self.out)["temporal_rmse"], 0)

    def test_reject_drift_and_partial_runs(self):
        a = self.run_dir("a", [10, 20])
        for name, b in (("camera", self.run_dir("b", [10, 20], target=55)),
                        ("scene", self.run_dir("c", [10, 20], signature=99)),
                        ("count", self.run_dir("d", [10])),
                        ("incomplete", self.run_dir("e", [10, 20], complete=False))):
            with self.subTest(name=name), self.assertRaises(ValueError):
                compare(a, b, self.root / name)

    def test_reject_wrong_png_size(self):
        a = self.run_dir("a", [10])
        b = self.run_dir("b", [10])
        Image.new("RGB", (3, 2)).save(b / "final.png")
        with self.assertRaises(ValueError):
            compare(a, b, self.out)


if __name__ == "__main__":
    unittest.main()
