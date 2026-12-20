"""Run instrumented FogInject fixtures, including the common history/write epilogue, via DXC.

Resource reads and lighting helpers use controlled finite values. Validate RGBA against an
independent reference *and* check the costly operations reached by the production entry.
Does not predict GPU time. Run: DXC=/path/to/dxc python tools/test_froxel_lighting_gates.py
"""
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

HLSL = Path(__file__).resolve().parents[1] / 'shader/hlsl'
DXC = os.environ.get('DXC', 'dxc')
# gasOnly, artistic strength, gas, height fog, geometry visibility, active history
CASES = (
    (1, 1, 0, 0, 1, 0), (1, 1, 0, 0, 1, 1), (1, 1, .125, 0, 1, 0),
    (1, 1, .125, 0, 0, 1), (0, 0, 0, 0, 1, 0), (0, 0, 0, .25, 0, 1),
    (0, 0, .125, .25, 1, 0), (0, 1, 0, 0, 1, 0), (0, 1, .125, .25, 1, 1),
    (0, 1, .125, .25, 0, 1), (0, .000001, 0, 0, 1, 0), (0, 0, .125, 0, 1, 0),
)
LIGHTS = 32
MOCK = """
static uint4 Extent=uint4(1,1,0,32), FroxelExtent=uint4(1,1,1,0), Features;
static float4 CameraPosition, PrevCameraPosition, FogDepth, FogMedium1, GasVolumeMax;
static const float4 FogMedium0 = 1, HeightFogParams1 = 1, CloudLighting = 1;
static const float4 FogAmbientColor = .5f, FogRayleighColor = .5f, CloudTrace = 1, CloudTemporal = 1;
static const float4x4 InvViewProjection = (float4x4)0;
static const float CloudSolarRadius = 1;
static float gasValue, hfValue, shadow, historyWeight;
static float4 outputColor;
static uint4 costs;  // explicit light fetches, grid candidates, gas optical taps, cloud shaft traces
static uint hist;
float Hash(uint value) { return .5f; }
float3 ViewRay(float2 uv) { return float3(0,1,0); }
float SliceToDistance(float slice) { return slice; }
float3 CameraRayOrigin(float2 uv, float3 p, float4x4 m) { return 0; }
void EvaluateMedium(float3 p, out float global, out float3 local, out float sigma)
{
    global = Features.x & 8 ? 0 : .25f;
    local = Features.x & 8 ? 0 : .125f;
    sigma = global;
}
float GasExtinctionAt(float3 p) { return gasValue; }
bool HeightFogEnabled() { return hfValue > 0; }
float HeightFogLocalExtinction(float3 p) { return hfValue; }
struct FogLightPhase { float x; };
struct FogHG { float x; };
FogLightPhase PrepareFogLightPhase(float d) { return (FogLightPhase)0; }
FogHG PrepareFogHG(float d) { return (FogHG)0; }
float HenyeyGreenstein(float c, FogHG hg) { return 1; }
float FogScatteringCosine(float3 l, float3 v) { return 1; }
float3 FogLightResponse(float cosine, FogLightPhase phase, float density) { return 1; }
float StageVolumeDensity(float x) { return 1; }
float StageRangeAttenuation(float d,float r,float v) { return 1; }
float SampleIesProfile(float4 p,float3 d,float3 o) { return 1; }
float TraceVisibility(float3 p, float3 l, float range, uint slot) { return shadow; }
float FroxelCloudVisibility(uint3 i,float3 p,float3 r,float d,float3 s,float j,float e)
{ ++costs.w; return .25f; }
float CloudLightTransmittance(float3 p,float3 l,float r) { return .5f; }
float HeightFogSunPhases(float c) { return 1; }
float HeightFogLightOpticalDepth(float3 p, float3 l) { return 1; }
float HeightFogSunResponse(float a, float b, float v) { return .125f + .5f*v; }
float3 HeightFogFroxelAmbient(float3 r,float3 irr) { return .125f + irr; }
float GasTransmittance(float3 p,float3 l) { costs.z += 8; return .5f; }
float3 MegaLightsFogScattering(uint3 id,float3 p,float3 v,FogLightPhase phase)
{
    if ((Features.x & 8u) != 0u) return 0; // UploadConstants disables grid in gas-only mode.
    costs.y += 23; // fixture cell has 23 candidates.
    return .25f;
}
bool TryFroxelHistory(float3 c,out float3 uv) { uv = .5f; return true; }
float4 SampleHistory(float3 uv) { ++hist; return float4(.75f,.5f,.25f,.125f); }
float3 FogStorageRadiance(float3 c) { return clamp(c,-65504,65504); }
FogLight ReadLight(uint i) {
    ++costs.x;
    FogLight l = (FogLight)0;
    l.DirectionRange = float4(0,1,0,1);
    l.Color = float4(1,.5,.25,1);
    l.Extras = float4(0,0,1,i==0);
    return l;
}
"""
MAIN = """
RWStructuredBuffer<uint4> Results;
void check(uint i,uint gasOnly,float strength,float gas,float hf,float vis,bool useHistory) {
    Features = uint4(gasOnly ? 8u : 0u,0,0,0);
    FogMedium1.w=strength; gasValue=gas; hfValue=hf; shadow=vis;
    PrevCameraPosition.w=useHistory?1:0; FogDepth.w=useHistory?.75f:0;
    costs=0; hist=0;
    FogInject(0);
    Results[3*i]=asuint(outputColor);
    Results[3*i+1]=costs;
    Results[3*i+2]=hist.xxxx;
}
[numthreads(1,1,1)] void main(){
"""


def reference(gas_only, strength, gas, hf, vis, hist):
    art = strength if not gas_only else 0
    rgb = []
    for ch, h in zip((1, .5, .25), (.75,.5,.25)):
        incident = ch * .25
        color = 0 if gas_only else .125 + .5 * .5 * .25 + .25 * art
        color += art * ch * vis * (LIGHTS - 1 + .25)
        color += gas * ch * vis * .5 * (LIGHTS - 1 + .5) + .5 * gas
        color += hf * (incident * (.125 + .5 * vis) + .125 + incident)
        rgb.append(color + (min(h, color * 2 + .00001) - color) * (.75 if hist else 0))
    sigma = gas + hf + (0 if gas_only else .25)
    return rgb + [sigma + (.125 - sigma) * (.75 if hist else 0)]


def test_froxel_lighting_gates():
    shader = (HLSL/'AdvancedEffectsCS.hlsl').read_text(encoding='utf-8-sig')
    light = re.search(r'^struct FogLight\n\{.*?^\};',shader,re.M|re.S)[0]
    q = re.search(r'^bool2 FroxelSunShadowQueries\(.*?^\}',shader,re.M|re.S)[0]
    entry = re.search(r'^\[numthreads\([^)]*\)\] void FogInject\(.*?^\}',shader,re.M|re.S)[0]
    entry = entry[entry.index('void FogInject'):].replace(' : SV_DispatchThreadID','').replace('[loop]', '[unroll]')
    entry = entry.replace('FogLights[lightIndex]', 'ReadLight(lightIndex)').replace('FroxelOut[id]', 'outputColor')
    entry = entry.replace('FroxelHistory.SampleLevel(LinearClamp, historyUv, 0)', 'SampleHistory(historyUv)')
    body = '\n'.join(f'check({i},{",".join(map(str, case))});' for i,case in enumerate(CASES))
    with tempfile.TemporaryDirectory(prefix='froxel_gates_') as tmp:
        work = Path(tmp)
        probe, asm = work/'gates.hlsl', work/'gates.ll'
        probe.write_text(light + MOCK + q + entry + MAIN + body + '\n}',encoding='utf-8')
        args = [DXC,'-WX','-Ges','-HV','2021','-O3','-Zpc','-Fo',work/'check.dxil']
        subprocess.run([*args,'-T','cs_6_0','-E','main','-Fc',asm,probe],check=True)
        stores = re.findall(r'call void @dx.op.bufferStore.i32\(i32 69,.*?, i32 (\d+), i32 0, '
                            r'i32 (-?\d+), i32 (-?\d+), i32 (-?\d+), i32 (-?\d+),',asm.read_text())
        result = {int(i):tuple(int(x) for x in words) for i,*words in stores}
        assert len(result) == 3*len(CASES), ('expected fully evaluated shader counters and RGBA',len(result))
        failures = []
        for i,case in enumerate(CASES):
            gas_only, strength, gas, hf, vis, hist = case
            actual = struct.unpack('<4f', struct.pack('<4I', *(x & 0xffffffff for x in result[3*i])))
            expected = reference(*case)
            assert all(abs(a-b)<1e-5*max(abs(b),1) for a,b in zip(actual,expected)), (i,actual,expected)
            assert result[3*i+2][0]==hist, ('history skipped',i)
            lit = not gas_only and strength>0
            costs = (LIGHTS if lit or gas or hf else 0, 23 if lit else 0,
                     8*LIGHTS if gas and vis else 0, int(bool((lit and vis) or hf)))
            if result[3*i+1]!=costs:
                failures.append((i,result[3*i+1],costs))
        assert not failures, ('unexpected light fetch / grid / gas / shaft work',failures)
        for model, defines in (('cs_6_0',['-DFOG_NO_RAY_QUERY=1']), ('cs_6_5',[])):
            subprocess.run([*args,'-T',model,'-E','FogInject',*defines,HLSL/'AdvancedEffectsCS.hlsl'],check=True)
    print(f'PASS: {len(CASES)} production FogInject fixtures, RGBA, history, light/optical call budgets; raster/DXR DXIL')


if __name__ == '__main__':
    test_froxel_lighting_gates()
