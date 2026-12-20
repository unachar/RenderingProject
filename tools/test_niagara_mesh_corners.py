"""Compare the production mesh-particle branch with its original face-wise emitter.
Linux: add DirectXMath/Inc and sal.h to CPATH. On Windows use a VS developer prompt.
"""
from pathlib import Path
import os
import subprocess
import tempfile


def code_block(src, marker):
    start = src.index(marker)
    body = src.index("{", start)
    depth = 1
    for end in range(body + 1, len(src)):
        depth += (src[end] == "{") - (src[end] == "}")
        if depth == 0:
            return src[body:end + 1]
    raise ValueError(marker)


def fixture():
    src = (Path(__file__).resolve().parents[1] / "source/rendering/niagararenderer.cpp").read_text(encoding="utf-8-sig")
    vertex = "struct Vertex " + code_block(src, "struct Vertex\n") + ";"
    quad = ("void Quad(std::vector<Vertex>& vertices, const std::array<XMVECTOR, 4>& points, "
            "const XMFLOAT4& color, float round) " + code_block(src, "void Quad("))
    mesh = code_block(src, "if (item.Emitter->Renderer == Niagara::RendererKind::Mesh)")
    return r"""
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
#include <vector>
#include <DirectXMath.h>
using namespace DirectX;
struct ParticleData { XMFLOAT3 Position; float Size; };
struct EmitterData { bool LocalSpace; };
struct Item { const ParticleData* Particle; const EmitterData* Emitter; XMFLOAT4 Color; };
""" + vertex + quad + r"""
static unsigned transforms, offsets;
static XMVECTOR XM_CALLCONV CountTransform(FXMVECTOR v, FXMMATRIX m) {
    ++transforms;
    return XMVector3TransformCoord(v, m);
}
static XMVECTOR XM_CALLCONV CountScale(FXMVECTOR v, float s) {
    ++offsets;
    return XMVectorScale(v, s);
}
#define XMVector3TransformCoord CountTransform
#define XMVectorScale CountScale
void Actual(std::vector<Vertex>& vertices, const Item& item, FXMMATRIX world)
""" + mesh + r"""
#undef XMVector3TransformCoord
#undef XMVectorScale
void Reference(std::vector<Vertex>& vertices, const Item& item, FXMMATRIX world) {
    for (int axis = 0; axis != 3; ++axis) {
        for (float side : {-1.f, 1.f}) {
            std::array<XMVECTOR, 4> corners;
            for (int c = 0; c < 4; ++c) {
                float xyz[3];
                xyz[axis] = side;
                xyz[(axis + 1) % 3] = (c & 1) ? 1.f : -1.f;
                xyz[(axis + 2) % 3] = (c & 2) ? 1.f : -1.f;
                XMVECTOR v = XMVectorSet(xyz[0], xyz[1], xyz[2], 0.f);
                v = XMVectorScale(v, item.Particle->Size * 0.5f);
                v = XMVectorAdd(XMLoadFloat3(&item.Particle->Position), v);
                corners[c] = item.Emitter->LocalSpace ? XMVector3TransformCoord(v, world) : v;
            }
            auto color = item.Color;
            const float light = 0.55f + axis * 0.15f;
            color.x *= light; color.y *= light; color.z *= light;
            Quad(vertices, corners, color, 0);
        }
    }
}
int main() {
    static_assert(sizeof(Vertex) == 10 * sizeof(float));
    std::mt19937 rng(0x6eed);
    std::uniform_real_distribution<float> range(-8, 8);
    auto sample = [&]() { return range(rng); };
    std::vector<Vertex> expected, actual;
    int cases = 0;
    for (int n = 0; n < 1024; ++n) {
        ParticleData particle{{sample(), sample(), sample()}, std::fabs(sample()) + 0.125f};
        XMFLOAT4 color{sample(), sample(), sample(), sample()};
        XMFLOAT4X4 fm;
        for (auto& row : fm.m) for (float& component : row) component = sample();
        // Both scene-affine and projective homogeneous divides, including signed zero and tiny radii.
        if (n % 2 == 0) {fm._14 = fm._24 = fm._34 = 0; fm._44 = 1;}
        if (n % 31 == 0) {particle.Position = {-0.f, 0.f, -0.f}; particle.Size = std::numeric_limits<float>::min();}
        auto world = XMLoadFloat4x4(&fm);
        if (n == 0) world = XMMatrixIdentity();
        if (n == 1) world = XMMatrixScaling(-2.f, 0.f, .5f) * XMMatrixTranslation(-4.f, 7.f, 8.f);
        for (bool local : {false, true}) {
            EmitterData emitter{local};
            Item item{&particle, &emitter, color};
            expected.clear(); actual.clear();
            Reference(expected, item, world);
            Actual(actual, item, world);
            if (actual.size() != 36 || expected.size() != 36 ||
                std::memcmp(actual.data(), expected.data(), 36 * sizeof(Vertex)) != 0) {
                std::fprintf(stderr, "Vertex, winding, UV, roundness or face-color mismatch: n=%d local=%d\n", n, local);
                return 1;
            }
            ++cases;
        }
    }
    std::printf("%d particles, %u vertices identical, %u local transforms, %u corner scales\n",
                cases, unsigned(cases) * 36u, transforms, offsets);
    if (transforms > unsigned(cases/2) * 8u || offsets > unsigned(cases) * 8u) {
        std::fprintf(stderr, "Mesh corners rebuilt more than once per particle\n"); return 2;
    }
    return 0;
}
"""


def test_mesh_corners():
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)
        (path / "corners.cpp").write_text(fixture(), encoding="utf-8")
        if os.name == "nt":
            cmd = ["cl", "/nologo", "/EHsc", "/std:c++17", "/O2", "corners.cpp", "/Fe:corners.exe"]
        else:
            cmd = [os.environ.get("CXX", "c++"), "-std=c++17", "-O2", "-ffp-contract=off",
                   "-Wno-ignored-attributes", "corners.cpp", "-o", "corners.exe"]
        subprocess.run(cmd, cwd=tmp, check=True)
        subprocess.run([str(path / "corners.exe")], cwd=tmp, check=True)


if __name__ == "__main__":
    test_mesh_corners()
