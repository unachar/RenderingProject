"""Run from a VS x64 developer prompt: python tools/material_instance_path_test.py.

Extract the editor entry point and exercise it against the real serializers,
asset registry and filesystem in a fresh scratch directory. Only UI/runtime
callback plumbing is stubbed.
"""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[1]
editor = (root / "source/editor/materialgrapheditor.cpp").read_text(encoding="utf-8-sig")
start = editor.index("    bool CreateMaterialInstance(")
end = editor.index("\n    }", start) + len("\n    }")
# Include helper definitions when the editor keeps path selection in a helper.
if "    enum class InstancePathState" in editor:
    start = editor.index("    enum class InstancePathState")

program = r"""
#define NOMINMAX
#include <windows.h>
#include "assetregistry.h"
#include "materialgraph.h"
#include <array>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
namespace fs = std::filesystem;

static fs::path blocked;
static DWORD WINAPI Probe(const wchar_t* path)
{
    if (!blocked.empty() && blocked == path)
    {
        SetLastError(ERROR_ACCESS_DENIED);
        return INVALID_FILE_ATTRIBUTES;
    }
    return GetFileAttributesW(path);
}

struct GraphDocument {
    bool Dirty = false;
    MaterialGraph SavedGraph;
    std::string Error, Status;
};
namespace MaterialManager {
    AssetRegistry& Registry() { static AssetRegistry registry(fs::current_path()); return registry; }
    struct Runtime { MaterialAssetData Editing; };
    Runtime& GetRuntime(AssetHandle) { static Runtime runtime; return runtime; }
    void Revert(AssetHandle) {}
    void Discard(AssetHandle) {}
}
namespace MaterialGraphEditor {
    AssetHandle opened;
    void ForgetMaterial(AssetHandle) {}
    void OpenMaterial(AssetHandle handle) { opened = handle; }
}
std::string Utf8(const fs::path& p)
{
    const auto cp = p.u8string();
    return std::string(cp.begin(), cp.end());
}
#define CHECK(c) do { if (!(c)) { std::cerr << "FAIL: " #c << '\n'; std::exit(1); } } while (false)
""" + editor[start:end].replace("GetFileAttributesW(", "Probe(") + r"""

static void Write(const fs::path& target)
{
    std::ofstream out(target, std::ios::binary);
    out << "existing bytes";
    CHECK(out.good());
}

static void Preserved(const fs::path& target)
{
    std::ifstream in(target, std::ios::binary);
    const std::string actual{std::istreambuf_iterator<char>(in), {}};
    CHECK(actual == "existing bytes");
}

struct Fixture
{
    fs::path Folder;
    AssetHandle Parent;
    GraphDocument Doc;
    explicit Fixture(const wchar_t* testName)
    {
        Folder = fs::current_path() / testName;
        fs::create_directory(Folder);
        const auto file = Folder / L"\u30c6\u30b9\u30c8.material";
        std::string error;
        const MaterialAssetData data;
        CHECK(MaterialSerializer::Save(file, data, error));
        Parent = MaterialManager::Registry().Register(file, AssetType::Material, error);
        CHECK(Parent != 0);
        Doc.SavedGraph = MaterialGraph::FromMaterial(data);
    }

    fs::path Candidate(int index)
    {
        return Folder / (L"\u30c6\u30b9\u30c8_Inst" + (index > 1 ? std::to_wstring(index) : L"") + L".material");
    }

    void ExpectOpen(int slot)
    {
        MaterialGraphEditor::opened = 0;
        CHECK(CreateMaterialInstance(Parent, Doc));
        auto created = MaterialManager::Registry().Resolve(MaterialGraphEditor::opened);
        CHECK(created == Candidate(slot));
        std::string error;
        MaterialGraph graph;
        created += L".graph.json";
        CHECK(MaterialGraph::Load(created, graph, error) && graph.InstanceParent == Parent);
    }
};

int main()
{
    {
        Fixture t(L"all-occupied");
        for (int i = 1; i <= 999; ++i) Write(t.Candidate(i));
        auto meta = t.Candidate(999);
        meta += L".meta";
        Write(meta);
        CHECK(!CreateMaterialInstance(t.Parent, t.Doc) && !t.Doc.Error.empty());
        for (int i = 1; i <= 999; ++i) Preserved(t.Candidate(i));
        Preserved(meta);
        CHECK(!fs::exists(t.Candidate(1000)));
    }

    constexpr std::array suffixes{L".meta", L".graph.json", L".graph.json.meta", L".graph.recovery.json",
                                  L".tmp", L".graph.json.tmp", L".meta.tmp"};
    for (size_t i = 0; i < suffixes.size(); ++i)
    {
        Fixture t((L"orphan-" + std::to_wstring(i)).c_str());
        auto sibling = t.Candidate(1);
        sibling += suffixes[i];
        Write(sibling);
        t.ExpectOpen(2);
        Preserved(sibling);
        CHECK(!fs::exists(t.Candidate(1)));
    }

    {
        Fixture t(L"orphan-bake");
        const auto bake = t.Folder / (t.Candidate(1).stem().wstring() + L"_GraphBake");
        fs::create_directory(bake);
        Write(bake / "preview.png");
        t.ExpectOpen(2);
        Preserved(bake / "preview.png");
    }

    {
        Fixture t(L"probe-error");
        blocked = t.Candidate(1);
        blocked += L".graph.json.meta";
        CHECK(!CreateMaterialInstance(t.Parent, t.Doc) && !t.Doc.Error.empty());
        CHECK(!fs::exists(t.Candidate(1)) && !fs::exists(t.Candidate(2)));
        blocked.clear();
        t.Doc.Error.clear();
        t.ExpectOpen(1);
    }

    {
        Fixture t(L"last-available");
        for (int i = 1; i < 999; ++i) Write(t.Candidate(i));
        t.ExpectOpen(999);
        Preserved(t.Candidate(998));
    }
    std::cout << "PASS: 999 occupied/998 occupied, orphan sidecars, bake, probe error and registration\n";
}
"""

build = root / "build/obj"
build.mkdir(parents=True, exist_ok=True)
jsoncpp = root / "External/RTXNS/external/donut/thirdparty/jsoncpp"
with TemporaryDirectory(prefix="material-instance-", dir=build) as temp:
    tmp = Path(temp)
    source = tmp / "instance.cpp"
    source.write_text(program, encoding="utf-8")
    assets = root / "source/assets"
    command = ["cl", "/nologo", "/O2", "/std:c++20", "/EHsc", "/utf-8",
               f"/I{root / 'tools/UnaLanguage/Server'}", f"/I{root / 'source'}", f"/I{root / 'source/ecs'}",
               f"/I{assets}", f"/I{jsoncpp / 'include'}",
               str(source), *(str(assets / name) for name in ("assetregistry.cpp", "materialasset.cpp", "materialgraph.cpp")),
               *(str(jsoncpp / "src/lib_json" / name) for name in ("json_reader.cpp", "json_value.cpp", "json_writer.cpp")),
               "/Fe:instance.exe", "/MP2"]
    subprocess.run(command, cwd=tmp, check=True)
    subprocess.run([str(tmp / "instance.exe")], cwd=tmp, check=True)

