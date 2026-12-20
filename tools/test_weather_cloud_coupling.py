"""Exercise weather→cloud parameter selection, actual sun dispatch decisions and wiring without a D3D device."""
from pathlib import Path
import os, subprocess, tempfile

ROOT = Path(__file__).resolve().parents[1]
CLOUD = ROOT / "source/rendering/cloud"

def main():
    fixture = (ROOT / "tools/weather_cloud_coupling_fixture.cpp.in").read_text()
    # Include the actual cache/dispatch, not a second implementation of its predicates.
    renderer = (CLOUD / "cloudrenderer.cpp").read_text(encoding="utf-8-sig")
    scaffold = (ROOT / "tools/cloud_sun_updates_fixture.cpp.in").read_text().split("int main()")[0]
    def section(start, stop):
        i = renderer.index(start)
        return renderer[i:renderer.index(stop,i)]
    for marker,start,stop in [
        ("@CONSTANTS@","    struct LayerConstants", "    struct FrameResources"),
        ("@STATE@","    constexpr UINT kSunVolumeUpdateFrames","    ComPtr<ID3D12PipelineState> g_RaymarchPso"),
        ("@DISPATCH@","    SunVolumeLayout MakeSunVolumeLayout","    void FillSimulationConstants")]:
        scaffold = scaffold.replace(marker, section(start,stop))
    fixture = fixture.replace("@SELECT@", section("    CloudWeather::Drive weather;", "    const auto wind = weather.Wind(g_Settings);"))
    integration = [
        'RenderQuality::HasProceduralWeather()', 'RenderQuality::GetWeatherSample()',
        'sample.RegionalWindX', 'sample.RegionalWindZ', 'sample.CloudCoverage',
        'weather.Coverage(constants.Layer.z)', 'weather.Coverage(target.Layer.z)',
        'weather.Wind(g_Settings)', 'CloudWind::Advance(g_Wind, wind.X, wind.Z, wind.Speed, deltaTime)',
        'weather.CutsHistory(g_LastWeather)', 'g_LastWeather = weather;']
    missing = [part for part in integration if part not in renderer]
    if missing:
        raise AssertionError(f"missing weather input/consumer connection: {missing}")
    prepare = section("void CloudRenderer::PrepareLighting(", "void CloudRenderer::Bind")
    assert prepare.index("weather.Coverage(constants.Layer.z)") < prepare.index("buffer.Sun = PrepareSunVolume(constants)")
    with tempfile.TemporaryDirectory(prefix="cloud-weather-") as t:
        work=Path(t); (work / "test.cpp").write_text(scaffold+"\n"+fixture)
        out=work / "test.exe"
        compiler = os.environ.get("CXX","cl" if os.name=="nt" else "c++")
        if Path(compiler).stem.lower() in ("cl","clang-cl"):
            args=["/nologo","/std:c++20","/EHsc","/utf-8",f"/I{CLOUD}","test.cpp"]
        else: args=["-std=c++20","-Wall","-Wextra","-Werror","-O2",f"-I{CLOUD}","test.cpp","-o",str(out)]
        subprocess.run([compiler,*args],cwd=work,check=True)
        subprocess.run([out],cwd=work,check=True)
if __name__ == "__main__": main()
