"""C++20, no GPU: exercise the actual prefab resolver, dependency revisions and manifest keys."""
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[1]
renderer = (root / "source/rendering/thumbnailrenderer.cpp").read_text(encoding="utf-8-sig")


def body(name, indent="    "):
    start = renderer.index(name)
    return renderer[start:renderer.index("\n" + indent + "}", start) + len(indent) + 2] + "\n"


source = r"""
#include "assets/thumbnailmanifest.h"
#include "assets/thumbnailcache.h"
#include <cassert>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;
struct ThumbnailPrepared {
    fs::path SourcePath;
    decltype(ThumbnailManifest::Dependencies) SourceDependencies;
    AssetType Type = AssetType::Prefab;
    uint64_t BaseKey = 31;
};
struct ThumbnailRenderer { static uint64_t SourceRevision(const fs::path&); };
""" + body("uint64_t Combine(") + body("uint64_t ThumbnailRenderer::SourceRevision(", "") + \
    body("uint64_t MeshDependencyRevision(") + body("std::filesystem::path PrefabMeshPath(") + r"""
uint64_t baseKey(const ThumbnailPrepared& input) {
""" + body("const auto manifestBaseKey = ") + r""";
    return manifestBaseKey(input.SourceDependencies);
}

ThumbnailManifest snapshot(const std::string& reference, const fs::path& expected) {
    ThumbnailPrepared input;
    input.SourcePath = fs::absolute("asset/nested/item.prefab");
    auto selected = PrefabMeshPath(input, reference);
    assert(selected == fs::absolute(expected).lexically_normal());
    input.SourceDependencies.emplace_back(selected, MeshDependencyRevision(selected));
    std::stringstream stream;
    ThumbnailManifest{baseKey(input), 1, input.SourceDependencies, input.SourcePath}.Write(stream);
    ThumbnailManifest manifest;
    assert(manifest.Read(stream));
    assert(manifest.Dependencies == input.SourceDependencies);
    return manifest;
}

bool valid(const ThumbnailManifest& manifest) {
    return manifest.Matches(manifest.BaseKey, manifest.SourcePath, MeshDependencyRevision);
}

int main() {
    fs::create_directories("asset/nested/asset");
    for (std::string ref : {"asset/model.obj", "asset/color.png", "asset/normal.png"}) {
        const auto fallback = fs::path("asset/nested") / ref;
        auto absent = snapshot(ref, fallback);
        assert(valid(absent));
        std::ofstream(ref) << "restored";
        assert(!valid(absent));
        auto preferred = snapshot(ref, ref);
        assert(valid(preferred) && preferred.Dependencies.size() == 1);
        std::ofstream(fallback) << "hidden";
        assert(valid(preferred));
        fs::remove(ref);
        assert(!valid(preferred));
        std::ofstream(ref + ".meta") << "existing metadata";
        auto local = snapshot(ref, fallback);
        assert(valid(local));
        std::ofstream(ref) << "again";
        assert(!valid(local));
        assert(snapshot(fs::absolute(ref).string(), ref).Dependencies.size() == 1);
        fs::remove(ref);
        local = snapshot(ref, fallback);
        fs::remove(fallback);
        assert(!valid(local));
    }

    auto alias = snapshot("asset/CASE.obj", "asset/nested/asset/CASE.obj");
    std::ofstream("asset/case.obj") << "case";
    assert(valid(alias) == !fs::is_regular_file("asset/CASE.obj"));
    const std::string indirect = "asset/missing-dir/../case.obj";
    if (!fs::is_regular_file(indirect)) { // Some systems require the intermediate directory to exist.
        auto nested = snapshot(indirect, "asset/nested/asset/case.obj");
        assert(valid(nested));
        fs::create_directory("asset/missing-dir");
        assert(!valid(nested));
    }
#ifdef _WIN32
    auto separated = snapshot("asset\\model.obj", "asset/nested/asset/model.obj");
    std::ofstream("asset/model.obj") << "restored";
    assert(!valid(separated));
#endif

    ThumbnailPrepared input;
    assert(PrefabMeshPath(input, "").empty() && input.SourceDependencies.empty());
    assert(baseKey(input) == input.BaseKey);
    input.SourcePath = fs::absolute("at-root.prefab");
    assert(PrefabMeshPath(input, "absent.obj") == fs::absolute("absent.obj"));
    assert(input.SourceDependencies.empty()); // Identical candidates need only the normal selected dependency.
    input.SourceDependencies.emplace_back("asset/legacy.obj", 0);
    assert(baseKey(input) != input.BaseKey); // Old fallback-only manifests lack the preferred dependency.
    input.Type = AssetType::Mesh;
    assert(baseKey(input) == input.BaseKey);
}
"""


if __name__ == "__main__":
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / "test.cpp").write_text(source, encoding="utf-8")
        if Path(compiler).stem.lower() == "cl":
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", f"/I{root / 'source'}"]
        else:
            flags = ["-std=c++20", f"-I{root / 'source'}", "-o", "test.exe"]
        subprocess.run([compiler, *flags, "test.cpp"], cwd=work, check=True, timeout=60)
        subprocess.run([str(work / "test.exe")], cwd=work, check=True, timeout=15)
        print("Prefab thumbnail dependencies: restore, fallback, sidecar, path identity and old cache checks passed.")
