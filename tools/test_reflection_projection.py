"""CPU-only DXR projection regression. On Linux, set CPATH to DirectXMath Inc and sal.h dirs."""
import os
from pathlib import Path
import subprocess
import tempfile

RENDERING = Path(__file__).resolve().parents[1] / 'source/rendering'


def section(file, start, end):
    text = (RENDERING / file).read_text(encoding='utf-8-sig')
    first = text.index(start)
    return text[first:text.index(end, first)]


def fixture():
    # Compile the actual NRD extraction and reflection reprojection code with only a frame
    # stand-in. The reference uses independent clip-space translation, not the helper under test.
    extract = section('raytracing.cpp', 'const auto projectionJitter =', 'nrdFrame.PreviousView =')
    restore = section('rayreflections.cpp', 'XMMATRIX projection = XMLoadFloat4x4(&nrdFrame.Projection);',
                      'XMStoreFloat4x4(&constants.InvViewProjection')
    return r'''
#include <algorithm>
#include <cstdio>
#include <initializer_list>
#include "scenedepth.h"
using namespace DirectX;
struct Frame { unsigned Width, Height; };
struct NrdFrame { XMFLOAT4X4 Projection; XMFLOAT2 Jitter; };

XMMATRIX RoundTrip(FXMMATRIX original, Frame frame)
{
    NrdFrame nrdFrame{};
    XMStoreFloat4x4(&nrdFrame.Projection, original);
''' + extract + restore + r'''
    return projection;
}

XMFLOAT3 Ndc(FXMVECTOR position, FXMMATRIX transform)
{
    XMFLOAT3 ndc;
    XMStoreFloat3(&ndc, XMVector3TransformCoord(position, transform));
    return ndc;
}

int main()
{
    int tested = 0;
    for (Frame frame : {Frame{640, 360}, Frame{1280, 719}, Frame{837, 1421}})
    {
        const float aspect = float(frame.Width) / float(frame.Height);
        const XMMATRIX bases[] = {
            XMMatrixPerspectiveFovLH(XM_PIDIV4, aspect, .1f, 100.f),
            XMMatrixOrthographicLH(8 * aspect, 8, .1f, 100.f),
            SceneDepth::InfiniteReverseZPerspectiveLH(XM_PIDIV4, aspect, .1f),
            SceneDepth::ReverseZOrthographicLH(8, aspect, .1f, 100.f)};
        for (unsigned mode = 0; mode < 4; ++mode)
        {
            const auto& base = bases[mode];
            for (XMFLOAT2 offset : {XMFLOAT2{0, 0}, XMFLOAT2{.5f, -.375f}, XMFLOAT2{-.25f, .4375f}})
            {
                const auto original = base * XMMatrixTranslation(2 * offset.x / frame.Width,
                                                                  -2 * offset.y / frame.Height, 0);
                const auto restored = RoundTrip(original, frame);
                XMFLOAT4X4 before, after;
                XMStoreFloat4x4(&before, base);
                XMStoreFloat4x4(&after, restored);
                if (offset.x == 0 && offset.y == 0)
                {
                    for (unsigned i = 0; i < 4; ++i)
                        for (unsigned j = 0; j < 4; ++j)
                            if (before.m[i][j] != after.m[i][j])
                                return 1;
                }
                const auto inverse = XMMatrixInverse(nullptr, restored);
                for (float z : {.11f, 2.f, 20.f, 80.f})
                {
                    const auto point = XMVectorSet(.01f, -.02f, z, 1);
                    const auto baseNdc = Ndc(point, base);
                    const auto screen = Ndc(point, restored);
                    const float x = (screen.x - baseNdc.x) * frame.Width * .5f;
                    const float y = (baseNdc.y - screen.y) * frame.Height * .5f;
                    if (std::abs(x - offset.x) > 1e-4f || std::abs(y - offset.y) > 1e-4f ||
                        screen.z != baseNdc.z)
                    {
                        std::fprintf(stderr, "projection=%u z=%g: pixel shift (%g, %g), expected (%g, %g)\n",
                                     mode, z, x, y, offset.x, offset.y);
                        return 2;
                    }
                    // Unproject the real GBuffer location with the restored matrix.
                    const auto gbuffer = Ndc(point, original);
                    const auto unprojected = XMVector3TransformCoord(XMLoadFloat3(&gbuffer), inverse);
                    const float error = XMVectorGetX(XMVector3Length(unprojected - point));
                    if (!(error <= 3e-4f * std::max(1.f, z)))
                    {
                        std::fprintf(stderr, "projection=%u z=%g: reconstruct error %g\n", mode, z, error);
                        return 3;
                    }
                    ++tested;
                }
            }
        }
    }
    std::printf("PASS: %d DXR jitter and depth reconstruction cases\n", tested);
}
'''


def test_reflection_projection():
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / 'projection.cpp'
        source.write_text(fixture(), encoding='utf-8')
        if os.name == 'nt':
            executable = Path(tmp) / 'projection.exe'
            flags = ['/nologo', '/std:c++20', '/EHsc', '/utf-8', '/O2', f'/I{RENDERING}', source]
        else:
            executable = Path(tmp) / 'projection'
            flags = ['-std=c++20', '-O2', f'-I{RENDERING}', source, '-o', executable]
        subprocess.run([os.environ.get('CXX', 'cl' if os.name == 'nt' else 'c++'), *flags],
                       check=True, cwd=tmp)
        subprocess.run([executable], check=True, cwd=tmp)


if __name__ == '__main__':
    test_reflection_projection()
