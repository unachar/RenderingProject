"""C++20 without the graphics device: test the VG thumbnail worker's bounds and output routing."""
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[1]
renderer = (root / "source/rendering/thumbnailrenderer.cpp").read_text(encoding="utf-8-sig")
first = renderer.index("    bool IsVirtualGeometryThumbnail(")
last = renderer.index("    std::filesystem::path PrefabMeshPath(", first)
algorithm = renderer[first:last]

source = r"""
#include "virtualgeometry/virtualgeometrypagecache.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cctype>
#include <limits>

namespace fs = std::filesystem;
using UINT = unsigned;
struct StaticModelVertex {
    std::array<float, 4> Position{}, Normal{}, TexCoord{}, Diffuse{};
};
using FXMVECTOR = const std::array<float, 4>&;
FXMVECTOR Load(const std::array<float, 4>* value) { return *value; }
#define XMLoadFloat2 Load
#define XMLoadFloat3 Load
#define XMLoadFloat4 Load
bool XMVector4IsNaN(FXMVECTOR value) {
    return std::any_of(value.begin(), value.end(), [](float component) { return std::isnan(component); });
}
bool XMVector4IsInfinite(FXMVECTOR value) {
    return std::any_of(value.begin(), value.end(), [](float component) { return std::isinf(component); });
}
struct ThumbnailPrepared {
    struct Part { UINT VertexCount = 0; bool UseVertexColor = false; };
    fs::path SourcePath;
    std::string Error;
    std::vector<StaticModelVertex> Geometry;
    std::vector<Part> MeshParts;
};
namespace VirtualGeometryPageCache {
    PageManifest fixture;
    std::vector<uint32_t> pages;
    unsigned opens = 0;
    uint32_t brokenPage = UINT32_MAX;
    bool Open(const fs::path&, PageManifest& out, std::string& error, uint64_t* remaining) {
        ++opens;
        if (*remaining == 0) {
            error = "metadata budget";
            return false;
        }
        --*remaining;
        out = fixture;
        return true;
    }
    bool ReadPage(const PageManifest&, uint32_t page, std::span<uint8_t>, std::string& error) {
        pages.push_back(page);
        if (page == brokenPage) {
            error = "damaged page";
            return false;
        }
        return true;
    }
}
bool badVertex = false;
bool AppendVirtualGeometryCluster(const VirtualGeometryGPUCluster& cluster, std::span<const uint8_t>,
                                  std::vector<StaticModelVertex>& vertices, std::vector<uint32_t>& indices) {
    vertices.emplace_back().Diffuse = {1.0f, badVertex ? std::numeric_limits<float>::infinity() : .5f, .7f, 1.0f};
    indices.resize(3 * cluster.TriangleCount, 0);
    return true;
}
unsigned ordinaryImports = 0;
void ImportThumbnailMesh(ThumbnailPrepared&, size_t) { ++ordinaryImports; }
""" + algorithm + r"""
using namespace VirtualGeometryPageCache;
int main() {
    fixture.Metadata.Roots = {0, 1, 2};
    fixture.Metadata.Clusters.resize(4); // Cluster 3 is a finer LOD and must not be read.
    for (unsigned i = 0; i < 4; ++i) {
        fixture.Metadata.Clusters[i].TriangleCount = 1;
        fixture.Metadata.Clusters[i].PageIndex = i % 2;
    }
    auto prepare = [](const char* path, VirtualGeometryThumbnailBudget& budget, size_t limit = 600000) {
        ThumbnailPrepared input;
        input.SourcePath = path;
        ReadThumbnailGeometry(input, limit, budget);
        return input;
    };
    VirtualGeometryThumbnailBudget budget;
    auto ready = prepare("model.VgP2", budget);
    assert(pages == std::vector<uint32_t>({0, 1}));
    assert(ready.Error.empty() && ready.Geometry.size() == 9 && ready.MeshParts.size() == 1);
    assert(ready.Geometry[0].Diffuse[1] == .5f && ready.MeshParts[0].UseVertexColor);
    assert(budget.RootPages == 62 && budget.References == 63 && budget.Vertices == 599991);
    assert(budget.MetadataBytes == 16ull * 1024 * 1024 - 1);

    pages.clear();
    assert(!prepare("model.vgmesh", budget, 8).Error.empty() && pages.empty());
    budget.RootPages = 1;
    assert(!prepare("model.vgmesh", budget).Error.empty() && pages.empty());
    budget.RootPages = 2;
    brokenPage = 1;
    auto corrupt = prepare("model.vgmesh", budget);
    assert(!corrupt.Error.empty() && corrupt.Geometry.empty() && corrupt.MeshParts.empty());
    assert(pages == std::vector<uint32_t>({0, 1}) && budget.RootPages == 0);
    const auto oldOpens = opens;
    assert(!prepare("model.vgmesh", budget).Error.empty() && opens == oldOpens);
    assert(prepare("model.obj", budget).Error.empty() && ordinaryImports == 1);

    badVertex = true;
    brokenPage = UINT32_MAX;
    budget = {};
    auto invalid = prepare("invalid.vgmesh", budget);
    assert(!invalid.Error.empty() && invalid.Geometry.empty() && invalid.MeshParts.empty());
    budget.MetadataBytes = 0;
    assert(prepare("model.vgmesh", budget).Error == "metadata budget");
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
        print("VG thumbnail: root order, bounded worker, malformed page, vertex color and mesh fallback passed.")
