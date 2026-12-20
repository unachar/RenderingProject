"""Check the cloud-sky altitude texture coordinates and the camera-independent cache contract."""
from bisect import bisect_right
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile


SHADERS = Path(__file__).resolve().parents[1] / "shader/hlsl"


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


def test_cloud_altitude_ambient():
    common = (SHADERS / "CloudCommon.hlsli").read_text(encoding="utf-8-sig")
    mappings = (SHADERS / "AtmosphereLutCommon.hlsli").read_text(encoding="utf-8-sig")
    build = (SHADERS / "AtmosphereLutCS.hlsl").read_text(encoding="utf-8-sig")
    constants = re.search(r"static const uint kCloudSkyAltitudeCount = (\d+);\s*"
                          r"static const float kCloudSkyAltitudes\[.*?\] = \{([^}]+)\};", mappings)
    count = int(constants[1])
    heights = [float(value) for value in constants[2].split(",")]
    assert count == len(heights) == 15 and heights == sorted(set(heights))
    assert heights[0] == 2 and heights[-1] == 100000
    kernel = function(build, "void BuildCloudSkyAmbient(")
    assert "[numthreads(16, 1, 1)]\nvoid BuildCloudSkyAmbient" in build
    assert "Parameters.x" not in kernel and "SunDirection.x" not in kernel and "SunDirection.z" not in kernel
    assert "index == kCloudSkyAltitudeCount" in kernel and "ground ? 0 : index" in kernel
    assert "ground ? 2.0 * tap.y : 1.0" in kernel
    assert "CloudSkyAmbientLut : register(t41, space1)" in common
    assert "const bool useWorldSky = groundSky.a > 0.5;" in common
    march = function(common, "CloudOutput MarchCloudRay(")
    # The old march's two endpoints and the experimental mixture's one representative sample.
    assert march.count("CloudSkyAtAltitude(") == 3
    assert "intervalSkyStart = 0.5 * (CloudSkyAtAltitude(" in march
    assert "intervalSkyEnd = 0.5 * (CloudSkyAtAltitude(" in march
    assert march.rindex("CloudSkyAtAltitude(") < march.index("[loop] while (sampleIndex < sampleCount)")
    assert "CloudUpperSkyMoments(sunDirection, skyRadiance, skyIrradianceOverPi)" in march
    for name in ("CloudRaymarchPS", "CloudPanoramaPS", "CloudCompositePS", "CloudResolvePS"):
        enabled = "#define CLOUD_USE_SKY_AMBIENT_LUT 1" in (SHADERS / (name + ".hlsl")).read_text()
        assert enabled == (name != "CloudResolvePS"), name

    probes = [-500, 1, 100001, 200000]
    probes.extend(x + margin for x in heights for margin in (-.25, 0, .25))
    for left, right in zip(heights, heights[1:]):
        probes.extend(left + (right-left)*w for w in (.1, .25, .5, .75, .9))
    lines = [constants[0], function(common, "float CloudSkyAltitudeU("),
             "RWStructuredBuffer<uint4> Out : register(u0);",
             "[numthreads(1,1,1)] void main() {"]
    lines.extend(f"Out[{i}]=asuint(float4(CloudSkyAltitudeU({h}),0,0,0));" for i,h in enumerate(probes))
    with tempfile.TemporaryDirectory() as directory:
        temp = Path(directory)
        (temp/"probe.hlsl").write_text("\n".join(lines + ["}"]), encoding="utf-8")
        subprocess.run([os.environ.get("DXC","dxc"), "-T","cs_6_0", "-E","main", "-HV","2021", "-O3","-WX",
                        "-Fo", temp/"probe.dxil", "-Fc", temp/"probe.ll", temp/"probe.hlsl"], check=True)
        asm = (temp/"probe.ll").read_text(encoding="utf-8")
    rows = dict((int(i),int(w) & 0xffffffff) for i,w in
                re.findall(r"@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, i32 (-?\d+), i32 0, i32 0, i32 0, i8 15\)", asm))
    assert set(rows) == set(range(len(probes))), len(rows)
    worst = 0
    for i, original in enumerate(probes):
        h = min(heights[-1],max(heights[0],original))
        k = min(len(heights)-2, bisect_right(heights,h)-1)
        interval = (h-heights[k])/(heights[k+1]-heights[k])
        u = struct.unpack("<f",struct.pack("<I",rows[i]))[0]
        target = (k+.5+interval)/(count+1)
        assert math.isfinite(u) and .5/(count+1) <= u <= (count-.5)/(count+1), (original,u)
        assert abs(u-target)<7e-8, (original,u,target)
        worst = max(worst,abs(u-target))
    print(f"PASS: {len(probes)} altitude interpolation coordinates; max error {worst:.3g}; "
          "view/ground/disabled contract and texture binding checked")


if __name__ == "__main__":
    test_cloud_altitude_ambient()
