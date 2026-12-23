"""Run the production sprite branch and check its rotation and velocity stretch on screen.
Linux: add DirectXMath/Inc and sal.h to CPATH (tools/una/stub has sal.h). On Windows use a VS developer prompt.
"""
from pathlib import Path
import os
import subprocess
import tempfile

from test_niagara_mesh_corners import code_block


def fixture():
    src = (Path(__file__).resolve().parents[1] / "source/rendering/niagararenderer.cpp").read_text(encoding="utf-8-sig")
    branch = src.index("if (item.Emitter->Renderer == Niagara::RendererKind::Mesh)")
    sprite = code_block(src[src.index("            else\n", branch):], "else")
    vertex = "struct Vertex " + code_block(src, "struct Vertex\n") + ";"
    quad = ("void Quad(std::vector<Vertex>& vertices, const std::array<XMVECTOR, 4>& points, "
            "const XMFLOAT4& color, float round) " + code_block(src, "void Quad("))
    return r"""
#undef NDEBUG
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <vector>
#include <DirectXMath.h>
using namespace DirectX;
struct ParticleData { XMFLOAT3 Velocity; float Size, Rotation, Stretch; };
struct EmitterData { bool LocalSpace; };
struct Item { const ParticleData* Particle; const EmitterData* Emitter; XMFLOAT3 Position; XMFLOAT4 Color; float Scale; };
""" + vertex + quad + r"""
std::vector<Vertex> Draw(const Item& item, FXMMATRIX world) {
    std::vector<Vertex> vertices;
    const auto right = XMVectorSet(1, 0, 0, 0), up = XMVectorSet(0, 1, 0, 0);
""" + sprite + r"""
    return vertices;
}
bool Near(const Vertex& v, float x, float y) { return std::abs(v.Position.x - x) < 1e-4f && std::abs(v.Position.y - y) < 1e-4f; }
int main() {
    EmitterData local{true}, scene{false};
    const auto turn = XMMatrixRotationZ(XM_PIDIV2);
    const auto quad = [&](ParticleData p, const EmitterData& e) {
        Item item{&p, &e, {0, 0, 0}, {1, 1, 1, 1}, 1};
        return Draw(item, turn);
    };
    // The first vertex is the top left corner of the sprite.
    auto v = quad({{0, 0, 0}, 2, 0, 1}, scene);
    assert(v.size() == 6 && Near(v[0], -1, 1));
    v = quad({{0, 0, 0}, 2, 90, 1}, scene);       // counterclockwise
    assert(Near(v[0], -1, -1));
    v = quad({{0, 0, 0}, 2, 360 * 7 + 90, 1}, scene);
    assert(Near(v[0], -1, -1));
    float width = 0, height = 0;
    const auto measure = [&] {
        width = height = 0;
        for (const auto& p : v) width = std::max(width, std::abs(p.Position.x)), height = std::max(height, std::abs(p.Position.y));
    };
    v = quad({{5, 0, 0}, 2, 45, 3}, scene);       // stretched along +X, whatever the rotation
    measure();
    assert(std::abs(width - 3) < 1e-4f && std::abs(height - 1) < 1e-4f);
    v = quad({{5, 0, 0}, 2, 0, 3}, local);        // the emitter turns +X into +Y
    measure();
    assert(std::abs(width - 1) < 1e-4f && std::abs(height - 3) < 1e-4f);
    v = quad({{0, 0, 9}, 2, 90, 3}, scene);       // moving straight at the camera: fall back to rotation
    assert(Near(v[0], -1, -1));
}
"""


def test_niagara_sprite_orientation():
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        (root / "test.cpp").write_text(fixture(), encoding="utf-8")
        if os.name == "nt":
            command = ["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "test.cpp", "/Fe:test.exe"]
        else:
            command = [os.environ.get("CXX", "c++"), "-std=c++20", "-O1", "test.cpp", "-o", "test.exe"]
        subprocess.run(command, cwd=root, check=True)
        subprocess.run([root / "test.exe"], check=True, timeout=10)


if __name__ == "__main__":
    test_niagara_sprite_orientation()
