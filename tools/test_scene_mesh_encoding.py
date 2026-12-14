"""Verify embedded scene vertex bytes and temporary allocations (x64 MSVC, C++20)."""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


root = Path(__file__).resolve().parents[1] / "source"
scene = (root / "editor/editorscene.cpp").read_text(encoding="utf-8-sig")
archive = (root / "scene/scenefile.h").read_text(encoding="utf-8-sig")
model = (root / "models/staticmodel.h").read_text(encoding="utf-8-sig")


def section(text, start, end):
    first = text.index(start)
    return text[first:text.index(end, first)]


# Exercise the writing branch directly, before the common JSON object wrapper.
packing = section(scene, "else if (archive.Writing() && mesh.NaniteMesh", 'archive.Object("meshVertices"')
helper = "    string EncodeSceneVertices("
source = r"""
#include <DirectXMath.h>
#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <random>
#include <span>
#include <string>
#include <type_traits>
#include <vector>
using namespace std;
using namespace DirectX;
""" + section(model, "struct StaticModelVertex\n", "struct VirtualGeometryGPUCluster;") + r"""
namespace SceneFile {
""" + section(archive, "    inline std::string EncodeBase64(", "    inline bool DecodeBase64(") + r"""
}
""" + (section(scene, helper, "\n    }") + "\n    }\n" if helper in scene else "") + r"""
static size_t allocations, requested;
void* operator new(size_t bytes) {
    ++allocations;
    requested += bytes;
    if (void* p = malloc(bytes ? bytes : 1)) return p;
    throw bad_alloc();
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }

string actual(const vector<StaticModelVertex>& vertices) {
    struct Geometry { const vector<StaticModelVertex>& CpuVertices; } geometry{vertices};
    struct Mesh { const Geometry* NaniteMesh; } mesh{&geometry};
""" + packing.partition("{")[2] + r"""
    return encoded;
}

string reference(const vector<StaticModelVertex>& vertices) {
    vector<float> packed;
    packed.reserve(vertices.size() * 12);
    for (const auto& v : vertices) {
        for (float value : {v.Position.x, v.Position.y, v.Position.z, v.Normal.x, v.Normal.y, v.Normal.z,
                            v.TexCoord.x, v.TexCoord.y, v.Diffuse.x, v.Diffuse.y, v.Diffuse.z, v.Diffuse.w}) {
            packed.push_back(value);
        }
    }
    return SceneFile::EncodeBase64(packed.data(), packed.size() * sizeof(float));
}

int main() {
    const array<uint32_t, 12> edges{
        0u, 0x80000000u, 1u, 0x807fffffu, 0x00800000u, 0x7f7fffffu, 0xff7fffffu,
        0x7f800000u, 0xff800000u, 0x7fc12345u, 0x7f800001u, 0xffc12345u
    };
    mt19937 rng(1214);
    for (size_t count : {0, 1, 2, 3, 18, 31, 256, 4097, 65536}) {
        vector<StaticModelVertex> vertices(count);
        for (size_t i = 0; i < count; ++i) {
            auto bits = edges;
            if (i) for (auto& word : bits) word = rng();
            vertices[i] = bit_cast<StaticModelVertex>(bits);
        }
        allocations = requested = 0;
        const string expected = reference(vertices);
        const size_t referenceBytes = requested;
        allocations = requested = 0;
        const string result = actual(vertices);
        assert(result == expected && result.size() == count * 64);
        if (count == 65536) {
            printf("65536 vertices: reference %zu B, writer %zu B, allocations=%zu\n",
                   referenceBytes, requested, allocations);
            if (requested + count * 48 > referenceBytes) return 1;
        }
    }
}
"""


def test_scene_mesh_encoding():
    with TemporaryDirectory() as tmp:
        path = Path(tmp)
        (path / "test.cpp").write_text(source, encoding="utf-8")
        subprocess.run(["cl", "/nologo", "/std:c++20", "/utf-8", "/EHsc", "/O2", "test.cpp"],
                       cwd=path, check=True, timeout=90)
        subprocess.run([path / "test.exe"], cwd=path, check=True, timeout=15)


if __name__ == "__main__":
    test_scene_mesh_encoding()
