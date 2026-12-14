"""Compare the editor's embedded mesh writer with packed vertices and the old JSON path (C++20)."""
from test_scene_archive_reads import root, run_archive_test, scene as archive, section, source as fixture


scene = (root / "source/editor/editorscene.cpp").read_text(encoding="utf-8-sig")
model = (root / "source/models/staticmodel.h").read_text(encoding="utf-8-sig")
writer = section(scene, "            if (mesh.PrimitiveType == 0)\n            {\n                if (archive.Hashing())",
                 "\n        }\n    }")
source = fixture.partition("struct XMFLOAT2")[0] + r"""
#include <bit>
#include <cstddef>
#include <cstdlib>
#include <new>
#include <random>
#include <span>
#if defined(_WIN32) || __has_include(<DirectXMath.h>)
#include <DirectXMath.h>
using namespace DirectX;
#else
""" + section(fixture, "struct XMFLOAT2", "struct XMFLOAT4X4") + r"""
#endif
using namespace std;
""" + section(model, "struct StaticModelVertex\n", "struct VirtualGeometryGPUCluster;") + r"""
namespace SceneFile {
""" + section(archive, "    inline void AppendBase64(", "    inline void Visit(Archive& a, NameComponent") + r"""
}
""" + section(scene, "    std::span<const std::byte> SceneVertexBytes(", "    template <typename T> void VisitLiveComponent") + r"""
static size_t largeAllocations, requested;
static bool rejectLarge;
void* operator new(size_t bytes) {
    // Catch a temporary packed-vertex array as well as any extra Base64 copies.
    if (bytes >= 65536 * sizeof(StaticModelVertex)) {
        if (rejectLarge) throw bad_alloc();
        ++largeAllocations;
    }
    requested += bytes;
    if (void* p = malloc(bytes ? bytes : 1)) return p;
    throw bad_alloc();
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }

void actual(SceneFile::Archive& archive, const vector<StaticModelVertex>& vertices) {
    struct Geometry { const vector<StaticModelVertex>& CpuVertices; } geometry{vertices};
    struct Mesh { const Geometry* NaniteMesh; uint64_t GeometryHash; int PrimitiveType; } mesh{&geometry, 71, 0};
""" + writer + r"""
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

void stream(string& body, const vector<StaticModelVertex>& vertices) {
    body.clear();
    SceneFile::Archive archive(body);
    int id = 123;
    archive("id", id);
    actual(archive, vertices);
}

int main() {
    // Non-vertex inputs also cover padding, escaped keys, following fields and empty data.
    const uint8_t symbols[] = {0xfb, 0xff, 0xff};
    assert(SceneFile::EncodeBase64(symbols, 1) == "+w==");
    assert(SceneFile::EncodeBase64(symbols, 2) == "+/8=");
    assert(SceneFile::EncodeBase64(symbols, 3) == "+///");
    mt19937 rng(1214);
    vector<uint8_t> bytes, decoded;
    for (size_t n = 0; n <= 258; ++n) {
        bytes.resize(n);
        for (auto& b : bytes) b = static_cast<uint8_t>(rng());
        const string encoded = SceneFile::EncodeBase64(bytes.data(), bytes.size());
        assert(encoded.size() == (n + 2) / 3 * 4);
        assert(SceneFile::DecodeBase64(encoded, decoded) && decoded == bytes);
        string body;
        SceneFile::Archive archive(body);
        archive.WriteBase64("k\"x", bytes.data(), bytes.size());
        int after = 7;
        archive("after", after);
        assert(body == R"("k\"x":")" + encoded + R"(","after":7)");
    }
    string prefix = "unchanged";
    try {
        SceneFile::AppendBase64(prefix, nullptr, SIZE_MAX);
        return 1;
    } catch (const length_error&) {}
    assert(prefix == "unchanged");

    const array<uint32_t, 12> edges{
        0u, 0x80000000u, 1u, 0x807fffffu, 0x00800000u, 0x7f7fffffu, 0xff7fffffu,
        0x7f800000u, 0xff800000u, 0x7fc12345u, 0x7f800001u, 0xffc12345u
    };
    string reusable;
    for (size_t count : {0, 1, 2, 3, 18, 31, 256, 4097, 65536, 65536, 17, 0}) {
        vector<StaticModelVertex> vertices(count);
        for (size_t i = 0; i < count; ++i) {
            auto bits = edges;
            if (i) for (auto& word : bits) word = rng();
            vertices[i] = bit_cast<StaticModelVertex>(bits);
        }
        const string expected = reference(vertices);
        assert(expected.size() == count * 64);
        Json::Value record;
        SceneFile::Archive write(SceneFile::Mode::Write, record);
        actual(write, vertices);
        if (count) {
            assert(record["meshVertices"]["floatsPerVertex"].asInt() == 12);
            assert(record["meshVertices"]["data"].asString() == expected);
        } else assert(record.isNull());

        // Hashing must use the geometry hash, not the payload or its length.
        uint64_t hash = 0, expectedHash = 0, geometryHash = 71;
        SceneFile::Archive hashArchive(hash);
        actual(hashArchive, vertices);
        SceneFile::Archive(expectedHash).HashBytes(&geometryHash, sizeof(geometryHash));
        assert(hash == expectedHash);

        string body;
        requested = largeAllocations = 0;
        stream(body, vertices);
        const auto total = requested, large = largeAllocations;
        const string referenceBody = count ? R"("id":123,"meshVertices":{"floatsPerVertex":12,"data":")" + expected + R"("})"
                                           : R"("id":123)";
        assert(body == referenceBody);
        const size_t previousCapacity = reusable.capacity();
        largeAllocations = 0;
        stream(reusable, vertices);
        assert(reusable == body);
        if (previousCapacity >= body.size()) assert(!largeAllocations);
        if (count == 65536) {
            printf("65536 vertices: fresh stream %zu B, 3 MiB+ allocations=%zu\n", total, large);
            if (large != 1) return 1;
            string retry;
            rejectLarge = true;
            try { stream(retry, vertices); return 1; }
            catch (const bad_alloc&) {}
            rejectLarge = false;
            stream(retry, vertices);
            assert(retry == body);
        }
    }
}
"""


def test_scene_mesh_encoding():
    run_archive_test(source)


if __name__ == "__main__":
    test_scene_mesh_encoding()
