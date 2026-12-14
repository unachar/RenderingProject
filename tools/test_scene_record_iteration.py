"""MSVC x64: verify JsonCpp scene traversal, validation order and sparse row handling."""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


root = Path(__file__).resolve().parents[1]
jsoncpp = root / "External/RTXNS/external/donut/thirdparty/jsoncpp"
scene = (root / "source/editor/editorscene.cpp").read_text(encoding="utf-8-sig")
load = scene[scene.index("ImGuiManager::LoadSceneWithOutcome("):]
validate = load[load.index("    unordered_map<EntityID, EntityID> idMap;"):load.index("    const auto beforeRelease")]
restore = load[load.index("    for (EntityID fileId : fileIds)"):load.index("\n    ModelManager::EndStaticModelPrefetch();")]

source = r"""
#include <json/json.h>
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
using namespace std;
using EntityID = unsigned;
constexpr EntityID g_kINVALID_ENTITY = UINT32_MAX;
enum class SceneLoadResult { Complete, Rejected, Partial };

struct Report {
    unsigned indexed = 0, allocations = 0, prefetch = 0;
    vector<pair<string, bool>> models;
    vector<EntityID> visits, discarded;
    vector<string> logs;
} report;

// Keep the real JsonCpp const/mutable iterators and count top-level array lookups only.
struct Records {
    Json::Value& data;
    auto begin() const { return as_const(data).begin(); }
    auto end() const { return as_const(data).end(); }
    auto begin() { return data.begin(); }
    auto end() { return data.end(); }
    auto size() const { return data.size(); }
    const auto& operator[](Json::ArrayIndex i) const { ++report.indexed; return as_const(data)[i]; }
    auto& operator[](Json::ArrayIndex i) { ++report.indexed; return data[i]; }
};
struct Root {
    Records rows;
    Records& operator[](string_view key) { assert(key == "entities"); return rows; }
};

void AddLog(const char* fmt, ...) {
    char message[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(message, sizeof message, fmt, args);
    va_end(args);
    report.logs.emplace_back(message);
}
namespace ModelManager {
    void PrefetchStaticModels(const vector<pair<string, bool>>& models) { ++report.prefetch; report.models = models; }
    void EndStaticModelPrefetch() {}
}
unsigned skipAllocation, failRestore;
bool fence = true;
struct Entity { EntityID id; EntityID GetID() const { return id; } };
namespace World {
    Entity CreateEntity() {
        unsigned n = ++report.allocations;
        return {n == skipAllocation ? g_kINVALID_ENTITY : n};
    }
    void DestroyEntity(Entity entity) { report.discarded.push_back(entity.id); }
}
namespace GraphicsDevice { bool WaitForGpuIdle() { return fence; } }
void markPartialSceneUnsaved() {}
void RestoreLoadedEntityAfterGpuIdle(EntityID id, Json::Value& record, const unordered_map<EntityID, EntityID>& mapping) {
    EntityID fileId = record["tag"].asUInt();
    assert(mapping.at(fileId) == id);
    report.visits.push_back(fileId);
    if (failRestore == id) throw runtime_error("restore");
}
SceneLoadResult readRows(Json::Value& data) {
    report = {};
    Root root{{data}};
    const auto& records = root["entities"];
    const auto recordCount = records.size();
""" + validate + restore + r"""
    return restored == recordCount ? SceneLoadResult::Complete : SceneLoadResult::Partial;
}

void reject(Json::Value rows, const string& diagnostic) {
    const auto original = rows;
    assert(readRows(rows) == SceneLoadResult::Rejected);
    assert(rows == original && report.logs == vector<string>{diagnostic});
    assert(report.allocations == 0 && report.prefetch == 0 && report.visits.empty());
}

int main() {
    Json::Value empty(Json::arrayValue);
    assert(readRows(empty) == SceneLoadResult::Complete && report.visits.empty());
    Json::Value sparse;
    sparse[2]["id"] = 9;
    reject(sparse, "シーンファイルが不正です: entities[0] がオブジェクトではありません");
    sparse[0]["id"] = 8;
    reject(sparse, "シーンファイルが不正です: entities[1] がオブジェクトではありません");
    sparse[1] = Json::nullValue;
    reject(sparse, "シーンファイルが不正です: entities[1] がオブジェクトではありません");
    sparse[2] = false;
    sparse[0]["staticModel"]["path"] = "unused.glb";
    sparse[0]["staticModel"]["convert"] = Json::arrayValue; // would throw if prefetched before full validation
    sparse[1]["id"] = -1;
    reject(sparse, "シーンファイルが不正です: entities[1].id が不正です");
    sparse[1]["id"] = 8;
    reject(sparse, "シーンファイルが不正です: entity id 8 が無効または重複しています");

    Json::Value rows;
    rows[0]["tag"] = rows[0]["id"] = 51;
    rows[1]["tag"] = 1; // absent id
    rows[2]["tag"] = 2;
    rows[2]["id"] = Json::nullValue;
    rows[3]["tag"] = rows[3]["id"] = 30;
    rows[0]["staticModel"]["path"] = "A.glb";
    rows[1]["staticModel"]["path"] = 3;
    rows[2]["staticModel"]["path"] = "B.glb";
    rows[2]["staticModel"]["convert"] = false;
    rows[3]["staticModel"]["path"] = "A.glb";
    const auto original = rows;
    assert(readRows(rows) == SceneLoadResult::Complete && rows == original);
    assert(report.visits == (vector<EntityID>{51, 1, 2, 30}));
    assert(report.prefetch == 1 && report.models == (vector<pair<string, bool>>{
        {"A.glb", true}, {"B.glb", false}, {"A.glb", true}}));
    skipAllocation = 2;
    assert(readRows(rows) == SceneLoadResult::Partial && report.visits == (vector<EntityID>{51, 2, 30}));
    skipAllocation = 0;
    failRestore = 2;
    assert(readRows(rows) == SceneLoadResult::Partial && report.discarded == vector<EntityID>{2});
    assert(report.visits == (vector<EntityID>{51, 1, 2, 30}));
    fence = false;
    assert(readRows(rows) == SceneLoadResult::Partial && report.discarded == (vector<EntityID>{3, 4}));
    assert(report.visits == (vector<EntityID>{51, 1}));

    failRestore = 0;
    fence = true;
    for (unsigned i = 4; i < 3000; ++i) rows[i]["tag"] = rows[i]["id"] = i + 100;
    assert(readRows(rows) == SceneLoadResult::Complete && report.visits.size() == 3000);
    printf("3000 records: %u top-level array index lookups\n", report.indexed);
    return report.indexed ? 1 : 0;
}
"""


def test_scene_record_iteration():
    with TemporaryDirectory() as tmp:
        path = Path(tmp)
        (path / "test.cpp").write_text(source, encoding="utf-8")
        files = [str(jsoncpp / f"src/lib_json/json_{part}.cpp") for part in ("reader", "value", "writer")]
        subprocess.run(["cl", "/nologo", "/std:c++20", "/utf-8", "/EHsc", "/O2",
                        f"/I{jsoncpp / 'include'}", "test.cpp", *files], cwd=path, check=True, timeout=120)
        subprocess.run([path / "test.exe"], cwd=path, check=True, timeout=15)


if __name__ == "__main__":
    test_scene_record_iteration()
