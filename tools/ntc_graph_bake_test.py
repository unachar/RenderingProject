"""Orchestration fixtures only. No RTXNTC binary or GPU is required."""
import json
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import ntc_graph_bake as ntc


def png_header(size):
    return b"\x89PNG\r\n\x1a\n\0\0\0\rIHDR" + struct.pack(">IIBB", size, size, 8, 6)


def dds(dxgi):
    header = bytearray(148)
    header[:4] = b"DDS "
    struct.pack_into("<I", header, 4, 124)
    struct.pack_into("<II", header, 12, 4, 4)
    struct.pack_into("<I", header, 28, 3)
    header[84:88] = b"DX10"
    struct.pack_into("<III", header, 128, dxgi, 3, 0)
    struct.pack_into("<I", header, 140, 1)
    return bytes(header) + bytes((8 if dxgi == 80 else 16) * 3)


class GraphBakeTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="ntc test & ")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.base = self.root / "Rock_BaseColor.png"
        self.out = self.root / "generated"
        self.cli = self.root / "ntc-cli.exe"
        self.cli.touch()  # subprocess.run is mocked, never launch this file.
        for name in ("BaseColor", "Normal", "MetallicRoughness", "AO", "Height", "Displacement"):
            (self.root / f"Rock_{name}.png").write_bytes(png_header(4))

    def fake_run(self, args, *, check):
        self.assertTrue(check)
        self.assertEqual(Path(args[0]), self.cli.resolve())
        if "--compress" in args:
            manifest = Path(args[args.index("--loadManifest") + 1])
            data = json.loads(manifest.read_text(encoding="utf-8"))
            self.assertEqual([t["channelSwizzle"] for t in data["textures"]], ["RGB", "RG", "RG", "R"])
            for tex in data["textures"]:
                self.assertTrue((manifest.parent / tex["fileName"]).is_file())
            self.assertEqual(data["textures"][2]["semantics"], {"Metallic": "R", "Roughness": "G"})
            self.assertIn("--generateMips", args)
            self.assertIn("--bitsPerPixel", args)
            Path(args[args.index("--saveCompressed") + 1]).write_bytes(b"mock-ntc")
        else:
            self.assertEqual(Path(args[args.index("--loadCompressed") + 1]).read_bytes(), b"mock-ntc")
            self.assertIn("--saveMips", args)
            self.assertIn("--vk", args)
            self.assertEqual(args[args.index("--bcFormat") + 1], "auto")
            dest = Path(args[args.index("--saveImages") + 1])
            for name, fmt in {"BaseColor": 99, "Normal": 83, "MetallicRoughness": 83, "AO": 80}.items():
                (dest / f"{name}.dds").write_bytes(dds(fmt))

    def run_tool(self):
        return ntc.convert(self.base, self.out, self.cli, 5.0, "vk")

    def test_bundle_and_report(self):
        with patch.object(subprocess, "run", side_effect=self.fake_run) as run:
            self.run_tool()
            self.assertEqual(run.call_count, 2)
        report = json.loads((self.out / "report.json").read_text(encoding="utf-8"))
        self.assertEqual(report["ntc_bytes"], 8)
        self.assertEqual(report["dds_bytes"], 148 * 4 + 48 * 3 + 24)
        self.assertEqual(report["combined_bytes"], 8 + report["dds_bytes"])
        self.assertEqual(report["input_png_bytes"], 4 * len(png_header(4)))
        self.assertEqual(len(report["dds"]), 4)
        data = json.loads((self.out / "manifest.json").read_text(encoding="utf-8"))
        self.assertEqual((self.out / data["textures"][0]["fileName"]).resolve(), self.base)
        self.assertEqual(self.base.read_bytes(), png_header(4))
        with self.assertRaises(FileExistsError):
            self.run_tool()

    def test_failure_never_publishes_an_incomplete_output(self):
        def fail_export(args, *, check):
            if "--loadCompressed" in args:
                raise subprocess.CalledProcessError(7, args)
            self.fake_run(args, check=check)

        with patch.object(subprocess, "run", side_effect=fail_export):
            with self.assertRaises(subprocess.CalledProcessError):
                self.run_tool()
        self.assertFalse(self.out.exists())

    def test_empty_package_skips_export(self):
        def empty(args, *, check):
            Path(args[args.index("--saveCompressed") + 1]).touch()

        with patch.object(subprocess, "run", side_effect=empty) as run:
            with self.assertRaisesRegex(ValueError, "empty package"):
                self.run_tool()
            run.assert_called_once()
        self.assertFalse(self.out.exists())

    def test_bad_rate_or_backend_never_runs_cli(self):
        with patch.object(subprocess, "run") as run:
            for rate, backend in [(0, "vk"), (21, "vk"), (float("nan"), "vk"), (5, "custom")]:
                with self.assertRaises(ValueError):
                    ntc.convert(self.base, self.out, self.cli, rate, backend)
            run.assert_not_called()

    def test_bad_mip_payload_rejected(self):
        path = self.root / "Normal.dds"
        path.write_bytes(dds(83)[:-1])
        with self.assertRaisesRegex(ValueError, "payload length"):
            ntc.check_dds(path, 4, 4, 83)

    def test_invalid_dds_rejected(self):
        def corrupt(args, *, check):
            self.fake_run(args, check=check)
            if "--saveImages" in args:
                (Path(args[args.index("--saveImages") + 1]) / "Normal.dds").write_bytes(dds(99))

        with patch.object(subprocess, "run", side_effect=corrupt):
            with self.assertRaises(ValueError):
                self.run_tool()
        self.assertFalse(self.out.exists())

    def test_missing_executable_and_mismatched_maps(self):
        self.cli.unlink()
        with self.assertRaises(FileNotFoundError):
            self.run_tool()
        self.cli.touch()
        (self.root / "Rock_Normal.png").write_bytes(png_header(8))
        with patch.object(subprocess, "run") as run:
            with self.assertRaisesRegex(ValueError, "size"):
                self.run_tool()
            run.assert_not_called()


if __name__ == "__main__":
    unittest.main()
