"""Run the real scene and thumbnail mesh decode gates against bundled JsonCpp (MSVC x64)."""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


root = Path(__file__).resolve().parents[1]
jsoncpp = root / "External/RTXNS/external/donut/thirdparty/jsoncpp"
scene = (root / "source/editor/editorscene.cpp").read_text(encoding="utf-8-sig")
archive = (root / "source/scene/scenefile.h").read_text(encoding="utf-8-sig")
renderer = (root / "source/rendering/thumbnailrenderer.cpp").read_text(encoding="utf-8-sig")


def section(text, start, end):
    first = text.index(start)
    return text[first:text.index(end, first)]


source = r"""
#include <json/json.h>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
#include <string_view>
#include <vector>
using namespace std;
namespace SceneFile {
""" + section(archive, "    inline bool DecodeBase64(", "    enum class Mode") + r"""
}
static size_t requested;
void* operator new(size_t bytes) {
    requested += bytes;
    if (void* p = malloc(bytes ? bytes : 1)) return p;
    throw bad_alloc();
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }

struct Result {
    bool upload = false;
    vector<uint8_t> bytes;
    bool operator==(const Result&) const = default;
};
Result restore(const Json::Value& record) {
    if (false) {}
""" + section(scene, 'else if (record.isMember("meshVertices")', "                vector<Vertex> vertices(") + r"""
                return {true, std::move(bytes)};
            }
            return {false, std::move(bytes)};
        }
    return {};
}

void thumbnail(const Json::Value& record, size_t limit, bool& accepted) {
""" + section(renderer, '            const auto& payload = record["meshVertices"];',
              "            part.Geometry.reserve(bytes.size() / stride);") + r"""
    accepted = true;
}

Result copyingReference(const Json::Value& record) {
    const auto& payload = record["meshVertices"];
    if (!payload["data"].isString() || payload.get("floatsPerVertex", 12).asInt() != 12) return {};
    Result out;
    out.upload = SceneFile::DecodeBase64(payload["data"].asString(), out.bytes) && out.bytes.size() % 48 == 0;
    return out;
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
    // Compare partial decoded prefixes too, not just the final accept/reject decision.
    for (int value = 0; value < 256; ++value) {
        for (size_t offset : {0, 1, 2, 3, 63, 64, 127}) {
            string input(128, 'A');
            input[offset] = static_cast<char>(value);
            data = Json::Value(input.data(), input.data() + input.size());
            assert(restore(record) == copyingReference(record));
        }
    }
    data = string(64, 'A') + string("\0AAA", 4);
    const auto embeddedNul = restore(record);
    assert(!embeddedNul.upload && embeddedNul.bytes.size() == 48);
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

    constexpr size_t size = 65536 * 64;
    data = string(size, 'A');
    requested = 0;
    const auto expected = copyingReference(record);
    const size_t copyingBytes = requested;
    requested = 0;
    const auto result = restore(record);
    const size_t restoreBytes = requested;
    record.clear();
    assert(result == expected && result.upload && result.bytes.size() == 65536 * 48);
    printf("65536 vertices: copying %zu B, restore %zu B\n", copyingBytes, restoreBytes);
    return restoreBytes + size > copyingBytes ? 1 : 0;
}
"""


def test_scene_mesh_decoding():
    with TemporaryDirectory() as tmp:
        path = Path(tmp)
        (path / "test.cpp").write_text(source, encoding="utf-8")
        files = [str(jsoncpp / f"src/lib_json/json_{part}.cpp") for part in ("reader", "value", "writer")]
        subprocess.run(["cl", "/nologo", "/std:c++20", "/utf-8", "/EHsc", "/O2",
                        f"/I{jsoncpp / 'include'}", "test.cpp", *files], cwd=path, check=True, timeout=120)
        subprocess.run([path / "test.exe"], cwd=path, check=True, timeout=15)


if __name__ == "__main__":
    test_scene_mesh_decoding()
