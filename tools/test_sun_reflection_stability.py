"""WARP regression for the analytic Sun highlight at terra's TSR input scale.

Run from a VS x64 developer prompt: python tools/test_sun_reflection_stability.py
No editor launch or RTX hardware required.
"""
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HLSL = ROOT / 'shader/hlsl'


def fixture(legacy=False):
    microfacet = (HLSL / 'PbrMicrofacet.hlsli').read_text(encoding='utf-8')
    # Running this fixture against the pre-fix shader exercises its unfiltered GGX.
    if legacy:
        microfacet = microfacet.replace('float PbrSunSpecularDistribution(', 'float UnusedFilteredDistribution(')
    if 'float PbrSunSpecularDistribution(' not in microfacet:
        microfacet += '''
float PbrSunSpecularDistribution(float3 N, float3 H, float3 L, float noH, float alpha2,
                                  float3 viewDx, float3 viewDy, float angularRadius) {
    return PbrGgxDistribution(noH, alpha2);
}
'''
    return microfacet + '''
RWStructuredBuffer<float4> Output;
float Halton(uint value, uint base) {
    float fraction = 1, result = 0;
    [loop] while (value > 0) {
        fraction /= base;
        result += fraction * (value % base);
        value /= base;
    }
    return result - .5f;
}
[numthreads(32, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
    const float3 n = float3(0, 1, 0);
    const float3 tangent = float3(1, 0, 0);
    const float elevation = .0984104f;
    const float3 sun = float3(0, elevation, sqrt(1.0f - elevation * elevation));
    const float3 idealView = float3(0, sun.y, -sun.z);
    const float3 up = float3(0, -idealView.z, idealView.y);
    const float pixel = 2 * tan(3.14159265f / 8) / 216;
    const bool control = id.y == 3;
    float roughness = id.y == 2 ? .5f : .04f;
    float alpha2 = roughness * roughness * roughness * roughness;
    if (id.y < 4) {
        // terra Ground authored roughness=0, shader floor=.04. Compare peak
        // and off-center samples over 96 Halton phases at 384x216 input.
        float3 ray = idealView + tangent * pixel * (Halton(id.x + 1, 2) + (id.y == 1 ? .4f : 0)) +
                                  up * pixel * Halton(id.x + 1, 3);
        float3 view = normalize(ray);
        float3 dx = control ? 0 : normalize(ray + tangent * pixel) - view;
        float3 dy = control ? 0 : normalize(ray + up * pixel) - view;
        float3 h = normalize(view + sun);
        float noh = saturate(dot(n, h));
        float oldD = PbrGgxDistribution(noh, alpha2);
        float newD = PbrSunSpecularDistribution(n, h, sun, noh, alpha2, dx, dy, control ? 0.0f : .00465f);
        Output[id.y * 96 + id.x] = float4(newD, oldD, 0, 0);
    } else {
        // Integrate D(H) NoH dOmega over the hemisphere with a transformed
        // polar grid straddling even the narrowest GGX axis.
        const float pi = 3.14159265f;
        [loop] for (uint i = id.x; i < 8192; i += 96) {
            float angle = ((i & 127u) + .5f) * (2 * pi / 128);
            float polar = (float(i >> 7u) + .5f) * (pi * .5f / 64);
            float radius = .02f * tan(polar);
            float3 h = normalize(float3(radius * cos(angle), 1, radius * sin(angle)));
            float newD = PbrSunSpecularDistribution(n, h, sun, h.y, alpha2,
                normalize(idealView + tangent * pixel) - idealView,
                normalize(idealView + up * pixel) - idealView, .00465f);
            float cosPolar = cos(polar);
            float jacobian = 2 * pi * radius * .02f * (pi * .5f) * h.y * h.y * h.y * h.y / (cosPolar * cosPolar);
            Output[4 * 96 + i] = float4(newD * jacobian / 8192, 0, 0, 0);
        }
    }
}
'''


def main():
    with tempfile.TemporaryDirectory(prefix='sun_reflection_') as folder:
        folder = Path(folder)
        shader = folder / 'fixture.hlsl'
        shader.write_text(fixture(legacy='--legacy' in sys.argv), encoding='utf-8')
        exe = folder / 'sun_reflection_test.exe'
        subprocess.run(['cl', '/nologo', '/std:c++17', '/EHsc', '/O2', str(ROOT/'tools/sun_reflection_test.cpp'),
                        '/Fe:' + str(exe), 'd3d11.lib', 'd3dcompiler.lib'], cwd=folder, check=True)
        subprocess.run([exe, shader], cwd=folder, check=True)
    lighting = (HLSL / 'SurfaceLighting.hlsli').read_text(encoding='utf-8')
    assert 'finiteSun && shading.Model == kShadingStandard' in lighting
    assert 'cbIndex >= 0 && !decalLight && cbIndex == CloudSunIndex()' in lighting


if __name__ == '__main__':
    main()
