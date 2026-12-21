"""Portable fixtures for the GPU benchmark comparison (no D3D12 accelerators required)."""
import csv
import json
from pathlib import Path
import tempfile
import unittest

from render_gpu_frame_compare import compare


def make_run(path, gpu, *, signature=31, width=1920, bad=None):
    path.mkdir()
    values = dict(scenario="startup-camera-path-v1", fixed_step_seconds="0.016666666666666666",
                  warmup=2, samples=4, dxr=1, nrd=1, requested_input_width=width,
                  requested_input_height=1080, requested_output_width=1920,
                  requested_output_height=1080, gpu_scope="direct-frame-commands",
                  direct_lighting=0, gi_resampling=0, lighting_workload="saved", dynamic_lights=0,
                  ray_telemetry_requested=0, configuration="Release", vendor_id=4318,
                  device_id=9637, dedicated_video_bytes=4294967296,
                  adapter_luid_high=0, adapter_luid_low=22, hardware_mesh_shaders=1,
                  hardware_dxr11=1, hardware_sampler_feedback=1, hardware_reserved_texture_tiles=1)
    (path/"metadata.txt").write_text("".join(f"{k}={v}\n" for k,v in values.items()))
    (path/"settings.cfg").write_bytes(b"Mode=Deferred\n")
    stats = dict(complete=True, frames=4, gpuSamples=4, fixedCamera=False,
                 frameMeanMs=15.0, cpuFrameMeanMs=13.0, gpuMeanMs=sum(gpu)/4)
    if bad == "summary":
        stats["gpuMeanMs"] += 2
    (path/"summary.json").write_text(json.dumps(stats))
    fields = ("Serial FrameIndex FrameMs CpuFrameMs GpuMs GpuValid SceneSignature InputWidth InputHeight "
              "OutputWidth OutputHeight DirectLightingMode LocalLights GiResamplingMode GiActive "
              "LightSamplesPerPixel LightSampleScale").split()
    with (path/"frames.csv").open("w",newline="") as f:
        writer=csv.writer(f); writer.writerow(fields)
        for i in (1,0,3,2): # delayed slots may be emitted out of order
            writer.writerow([100+i,2+i if bad!="duplicate" else 2,15,13,gpu[i],0 if bad=="invalid" else 1,
                             signature+i,width,1080,1920,1080,0,12,0,1,1,1])
    with (path/"passes.csv").open("w",newline="") as f:
        writer=csv.writer(f)
        writer.writerow("Serial Name CpuInclusiveMs GpuInclusiveMs GpuExclusiveMs Events ValidGpuEvents DroppedGpuEvents".split())
        for i,g in enumerate(gpu):
            writer.writerow([100+i,"Lighting",1,g,g/2,1,1,0])
            if bad=="pass": writer.writerow([100+i,"Other",1,"null","null",2,1,1])
            if i==0: writer.writerow([100+i,"Transient",1,1,1,1,1,0])


class ComparisonTest(unittest.TestCase):
    def test_success(self):
        with tempfile.TemporaryDirectory() as t:
            a,b=Path(t)/"a",Path(t)/"b"
            make_run(a,[9,10,11,10]); make_run(b,[4,5,3,4],bad="pass")
            r=compare(a,b)
            self.assertEqual(r["baseline"]["mean_ms"],10)
            self.assertEqual(r["candidate"]["mean_ms"],4)
            self.assertEqual(r["mean_reduction_percent"],60)
            self.assertTrue(r["candidate_mean_at_or_below_5ms"])
            self.assertFalse(r["quality_verified"])
            p={p["name"]:p for p in r["passes"]}
            self.assertEqual(p["Lighting"]["exclusive_mean_delta_ms"],-3)
            self.assertIsNone(p["Transient"]["exclusive_mean_delta_ms"])
            self.assertIsNone(p["Other"]["exclusive_mean_delta_ms"])
    def test_rejects_mismatches(self):
        for bad in ("summary","duplicate","invalid","settings","signature","size","hardware"):
            with self.subTest(bad=bad), tempfile.TemporaryDirectory() as t:
                a,b=Path(t)/"a",Path(t)/"b"
                make_run(a,[10]*4); make_run(b,[4]*4,bad=bad,signature=42 if bad=="signature" else 31,
                                             width=1280 if bad=="size" else 1920)
                if bad=="settings": (b/"settings.cfg").write_bytes(b"Mode=Other")
                if bad=="hardware":
                    f=b/"metadata.txt"; f.write_text(f.read_text().replace("device_id=9637","device_id=1"))
                with self.assertRaises(ValueError): compare(a,b)

if __name__=="__main__": unittest.main()
