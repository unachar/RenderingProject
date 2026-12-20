"""Run the scene upload and thumbnail decode gates with JsonCpp, plus the previous staging path as oracle."""
from pathlib import Path
from test_scene_archive_reads import run_archive_test


root = Path(__file__).resolve().parents[1]
scene = (root / "source/editor/editorscene.cpp").read_text(encoding="utf-8-sig")
archive = (root / "source/scene/scenefile.h").read_text(encoding="utf-8-sig")
types = (root / "source/rendering/rendertypes.h").read_text(encoding="utf-8-sig")
renderer = (root / "source/rendering/thumbnailrenderer.cpp").read_text(encoding="utf-8-sig")


def section(text, start, end):
    first = text.index(start)
    return text[first:text.index(end, first)]


source = r"""
#if __has_include(<json/json.h>)
#include <json/json.h>
#else
#include <jsoncpp/json/json.h>
#endif
#include <algorithm>
#include <array>
#include <span>
#include <cstddef>
#include <cstring>
#include <random>
#include <type_traits>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
#include <string_view>
#include <vector>
using namespace std;
#if defined(_WIN32) || __has_include(<DirectXMath.h>)
#include <DirectXMath.h>
using namespace DirectX;
#else
struct XMFLOAT2 { float x, y; };
struct XMFLOAT3 { float x, y, z; };
struct XMFLOAT4 { float x, y, z, w; };
#endif
""" + section(types, "struct Vertex\n", "enum class ShapeType") + r"""
namespace SceneFile {
""" + section(archive, "    inline void AppendBase64(", "    enum class Mode") + r"""
}
""" + section(scene, "    bool DecodeSceneVertices(", "    std::span<const std::byte> SceneVertexBytes(") + r"""
static size_t requested, payloadAllocations;
void* operator new(size_t bytes) {
    requested += bytes;
    payloadAllocations += bytes >= 65536 * sizeof(Vertex);
    if (void* p = malloc(bytes ? bytes : 1)) return p;
    throw bad_alloc();
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }

struct Result {
    bool upload = false;
    vector<Vertex> vertices;
    bool operator==(const Result& other) const {
        return upload == other.upload && vertices.size() == other.vertices.size() &&
            (vertices.empty() || !memcmp(vertices.data(), other.vertices.data(), vertices.size() * sizeof(Vertex)));
    }
};
Result restore(const Json::Value& record) {
    if (false) {}
""" + section(scene, 'else if (record.isMember("meshVertices")', "                if (!PrimitiveGeometry::UploadVertices(") + r"""
                return {true, std::move(vertices)};
            }
        }
    return {};
}

void thumbnail(const Json::Value& record, size_t limit, bool& accepted) {
""" + section(renderer, '            const auto& payload = record["meshVertices"];',
              "            part.Geometry.reserve(bytes.size() / stride);") + r"""
    accepted = true;
}

// Independent scalar reference: invalid quartets leave bytes from earlier quartets intact.
bool referenceDecode(string_view input, vector<uint8_t>& out) {
    out.clear();
    if (input.size() % 4) return false;
    out.reserve(input.size() / 4 * 3);
    constexpr string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i != input.size(); i += 4) {
        uint32_t n = 0;
        for (char ch : input.substr(i, 4)) {
            const auto v = ch == '=' ? 0 : alphabet.find(ch);
            if (v == string_view::npos) return false;
            n = (n << 6) | static_cast<uint32_t>(v);
        }
        out.push_back(static_cast<uint8_t>(n >> 16));
        if (input[i + 2] != '=') out.push_back(static_cast<uint8_t>(n >> 8));
        if (input[i + 3] != '=') out.push_back(static_cast<uint8_t>(n));
    }
    return true;
}

Result copyingReference(const Json::Value& record) {
    const auto& payload = record["meshVertices"];
    if (!payload["data"].isString() || payload.get("floatsPerVertex", 12).asInt() != 12) return {};
    const char *first, *last;
    assert(payload["data"].getString(&first, &last));
    vector<uint8_t> bytes;
    if (!referenceDecode(string_view(first, last - first), bytes) || bytes.size() % 48) return {};
    vector<Vertex> vertices(bytes.size() / 48);
    for (size_t i = 0; i < vertices.size(); ++i) {
        float f[12];
        memcpy(f, bytes.data() + i * 48, sizeof(f));
        vertices[i].Pos = {f[0], f[1], f[2]};
        vertices[i].Normal = {f[3], f[4], f[5]};
        vertices[i].Tex = {f[6], f[7]};
        vertices[i].Color = {f[8], f[9], f[10], f[11]};
    }
    return {true, std::move(vertices)};
}

int main() {
    Json::Value record(Json::objectValue);
    assert(!restore(record).upload && record.empty());
    auto& payload = record["meshVertices"];
    auto& data = payload["data"];
    for (const auto& wrong : {Json::Value(), Json::Value(true), Json::Value(4), Json::Value(Json::arrayValue)}) {
        data = wrong;
        assert(!restore(record).upload);
    }
    for (size_t n = 0; n <= 192; ++n) {
        data = string(n, 'A');
        assert(restore(record) == copyingReference(record));
        assert(restore(record).upload == (n % 64 == 0));
    }
    // Every byte, including embedded NUL and permissive '=' positions.
    // Rejected records never call UploadVertices.
    for (int value = 0; value < 256; ++value) {
        for (size_t offset : {0, 1, 2, 3, 63, 64, 127}) {
            string input(128, 'A');
            input[offset] = static_cast<char>(value);
            vector<uint8_t> actual, expected;
            assert(SceneFile::DecodeBase64(input, actual) == referenceDecode(input, expected) && actual == expected);
            data = Json::Value(input.data(), input.data() + input.size());
            assert(restore(record) == copyingReference(record));
        }
    }
    data = string(64, 'A') + string("\0AAA", 4);
    const auto embeddedNul = restore(record);
    assert(!embeddedNul.upload);
    vector<uint8_t> prefix;
    assert(!SceneFile::DecodeBase64(string(64, 'A') + string("\0AAA", 4), prefix) && prefix.size() == 48);
    data = "=" + string(63, 'A');
    assert(restore(record).upload); // Existing decoder permits '=' outside the final two positions.
    data = Json::StaticString("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
    assert(restore(record).upload);
    payload["floatsPerVertex"] = 11;
    assert(!restore(record).upload);
    payload["floatsPerVertex"] = 12;
    for (size_t count : {1, 2, 3, 6}) {
        data = string(count * 64, 'A');
        bool accepted = false;
        thumbnail(record, 3, accepted);
        assert(accepted == (count == 3));
    }

    mt19937 rng(20261220);
    // Accepted legacy padding patterns can reduce a larger upper bound by whole vertex records.
    for (const auto group : {"AAAA", "=AAA", "AA==", "A=A=", "====", "AA=A"}) {
        string input;
        for (size_t n = 0; n <= 192; ++n) {
            data = input;
            assert(restore(record) == copyingReference(record));
            input += group;
        }
    }
    const array<uint32_t, 12> bits{0u, 0x80000000u, 1u, 0x807fffffu, 0x00800000u, 0x7f7fffffu,
        0xff7fffffu, 0x7f800000u, 0xff800000u, 0x7fc12345u, 0x7f800001u, 0xffc12345u};
    // Use actual encoded bytes (including NaN payloads and random colors/normals), not just zero vertices.
    vector<uint32_t> words(65536 * 12);
    generate(words.begin(), words.end(), [&] { return rng(); });
    copy(bits.begin(), bits.end(), words.begin());
    data = SceneFile::EncodeBase64(words.data(), words.size() * sizeof(uint32_t));
    requested = payloadAllocations = 0;
    const auto expected = copyingReference(record);
    const auto copyingBytes = requested, stagingBuffers = payloadAllocations;
    requested = payloadAllocations = 0;
    const auto result = restore(record);
    const auto restoreBytes = requested, directBuffers = payloadAllocations;
    record.clear();
    assert(result == expected && result.upload && result.vertices.size() == 65536);
    assert(!memcmp(words.data(), result.vertices.data(), words.size() * sizeof(uint32_t)));
    printf("65536 vertices: staging/direct requested %zu/%zu B, payload allocations %zu/%zu\n",
           copyingBytes, restoreBytes, stagingBuffers, directBuffers);
    return !(stagingBuffers == 2 && directBuffers == 1 && restoreBytes + 65536 * sizeof(Vertex) <= copyingBytes);
}
"""


def test_scene_mesh_decoding():
    run_archive_test(source)


if __name__ == "__main__":
    test_scene_mesh_decoding()
