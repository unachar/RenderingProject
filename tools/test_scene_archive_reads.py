"""C++20: run the scene archive with bundled JsonCpp, or system JsonCpp for a sparse checkout."""
from pathlib import Path
import os
import shutil
import subprocess
from tempfile import TemporaryDirectory


root = Path(__file__).resolve().parents[1]
jsoncpp = root / "External/RTXNS/external/donut/thirdparty/jsoncpp"
scene = (root / "source/scene/scenefile.h").read_text(encoding="utf-8-sig")
components = (root / "source/ecs/componentmanager.h").read_text(encoding="utf-8-sig")


def section(text, start, end):
    first = text.index(start)
    return text[first:text.index(end, first)]


source = r"""
#include <cassert>
#include <cstdint>
#include <type_traits>
#include <string>
#include <string_view>
#include <stdexcept>
#include <unordered_map>
#include <vector>
#include <array>
#include <cstring>
#include <charconv>
#include <cmath>
#include <cstdio>
#if __has_include(<json/json.h>)
#include <json/json.h>
#else
#include <jsoncpp/json/json.h>
#endif
#include "materialasset.h"
using std::string;
using EntityID = uint32_t;
constexpr EntityID g_kINVALID_ENTITY = UINT32_MAX;
struct XMFLOAT2 { float x,y; };
struct XMFLOAT3 { float x,y,z; bool operator==(const XMFLOAT3&) const = default; };
struct XMFLOAT4 { float x,y,z,w; };
struct XMFLOAT4X4 { float m[4][4]; };
namespace TransformMath { bool Same(const XMFLOAT3& a, const XMFLOAT3& b) { return a == b; } }
""" + section(components, "struct TransformComponent\n", "struct StaticMeshData;") + \
    section(components, "struct NameComponent\n", "struct MoveComponent\n") + \
    section(components, "struct StaticModelComponent\n", "enum class MaterialMode") + r"""
namespace SceneFile {
""" + section(scene, "    inline void AppendBase64(", "    inline void Visit(Archive& a, ShaderComponent") + \
    section(scene, "    inline void Visit(Archive& a, StaticModelComponent", "    inline void Visit(Archive& a, AnimationModelComponent") + \
    section(scene, "    template <typename T> inline void Component(", "} // ") + r"""
}
using namespace SceneFile;

int main() {
    // Stream output also backs the change baseline and the deterministic scene writer.
    std::string body;
    Archive stream(body);
    std::string value = "日本語\"\\\n\r\t";
    value.push_back('\0');
    value += std::string(8192, 'A');
    std::string empty;
    stream("k\"x", value);
    stream("empty", empty);
    assert(body == R"("k\"x":"日本語\"\\\n\r\t\u0000)" + std::string(8192, 'A') + R"(","empty":"")");

    Json::Value record;
    NameComponent name;
    name.Name = "部屋";
    TransformComponent transform;
    transform.Position = {1,2,3};
    transform.Parent = 13;
    StaticModelComponent model;
    model.ModelPath = "asset/models/room.glb";
    bool present = true;
    const std::unordered_map<EntityID, EntityID> save{{13, 0}}, load{{0, 99}};
    Archive write(Mode::Write, record);
    write.EntityMap = &save;
    Component(write, "name", present, name);
    Component(write, "transform", present, transform);
    Component(write, "staticModel", present, model);
    assert(record["transform"]["parent"].asUInt() == 0);
    assert(!record["name"].isMember("folder"));

    // Use the same input tree for multiple reads, including missing keys, nulls and wrong types.
    Json::Value original = record;
    name = {};
    transform = {};
    model = {};
    Archive read(Mode::Read, record);
    read.EntityMap = &load;
    Component(read, "name", present, name);
    assert(present && name.Name == "部屋");
    Component(read, "transform", present, transform);
    assert(present && transform.Position.y == 2 && transform.Parent == 99);
    Component(read, "staticModel", present, model);
    assert(present && model.ModelPath == "asset/models/room.glb");
    Component(read, "absent", present, name);
    assert(!present && record == original);
    auto& t = record["transform"];
    t.removeMember("parent");
    t["position"][2] = "bad";
    transform.Position = {7,8,9};
    Component(read, "transform", present, transform);
    assert(present && transform.Parent == 99 && transform.Position.x == 7);
    for (auto invalid : {Json::Value(), Json::Value(-1), Json::Value(22), Json::Value("0")}) {
        t["parent"] = invalid;
        transform.Parent = 99;
        Component(read, "transform", present, transform);
        assert(transform.Parent == g_kINVALID_ENTITY);
    }
    record["name"] = 1;
    Component(read, "name", present, name);
    assert(!present && name.Name == "部屋");

    // Sparse and malformed entries must not shift the following IDs or insert nulls into the input.
    record["rows"][1] = "bad";
    record["rows"][2]["nested"]["id"] = 0;
    original = record;
    std::vector<EntityID> ids;
    read.Array("rows", ids, [](Archive& row, EntityID& id) {
        row.Object("nested", [&](Archive& item) { item.Entity("id", id); });
    });
    assert((ids == std::vector<EntityID>{0,0,99}));
    int fixed[2]{5,6};
    read.FixedArray("rows", fixed, [](Archive&, int&) { assert(false); });
    assert(fixed[0] == 5 && fixed[1] == 6 && record == original);
    record["rows"][0]["n"] = 42;
    read.FixedArray("rows", fixed, [](Archive& row, int& value) { row("n", value); });
    assert(fixed[0] == 42 && fixed[1] == 6);
    record.clear();
    assert(name.Name == "部屋" && model.ModelPath == "asset/models/room.glb");
}
"""


def run_archive_test(program):
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    msvc = Path(compiler).stem.lower() == "cl"
    flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2"] if msvc else ["-std=c++20", "-O2", "-o", "test.exe"]
    include = "/I" if msvc else "-I"
    files = ["test.cpp"]
    if (jsoncpp / "src/lib_json/json_value.cpp").exists():
        flags.append(include + str(jsoncpp / "include"))
        files.extend(str(jsoncpp / f"src/lib_json/json_{part}.cpp") for part in ("reader", "value", "writer"))
    else:
        files.append("jsoncpp.lib" if msvc else "-ljsoncpp")
    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / "test.cpp").write_text(program, encoding="utf-8")
        subprocess.run([compiler, *flags, include + str(root / "source/assets"), *files], cwd=work, check=True)
        subprocess.run([str(work / "test.exe")], cwd=work, check=True, timeout=10)


if __name__ == "__main__":
    run_archive_test(source)
    print("Scene archive: component round-trip, sparse arrays, defaults and entity remaps passed.")
