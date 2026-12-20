"""Compile the real browser cell's visual lookup, fallback icon and label calls with Dear ImGui.
Compare ordered draw buffers and labels to independent lookups; no DX12 or window required.
Run: python3 tools/test_asset_browser_visual_reuse.py (C++20 GCC/Clang).
"""
from pathlib import Path
import os
import re
import subprocess
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[1]
editor = root / "source/editor"
imgui = root / "External/ImGUI"
assets = (editor / "editorassets.cpp").read_text(encoding="utf-8-sig")


def section(start, end, src=assets):
    first = src.index(start)
    return src[first:src.index(end, first)]


icon = section("    void DrawAssetIcon(", "    string PathToUtf8(")
companion = section("    bool IsCompanionFile(", "    bool IsSceneAsset(")
label = section("    const char* AssetTypeLabel(", "    // #9")
cell = section("                    const ImVec2 cellPosition =", "                        auto [metaIter,")
resolve = section("const VectorIcons::AssetVisual visual =", ";", cell) + ";"
draw = section("DrawAssetIcon(", ";", cell).replace("ImGui::GetWindowDrawList()", "&actual") + ";"
tile_label, row_label = re.findall(r"AssetTypeLabel\(entries\[i\][^)]*\)", cell)

# The reference does each selection separately, with the original arguments.
# Only shape tessellation is shared; glyph/color/label selection is compared.
source = r'''
#include "assetbrowserlisting.h"
#include "editorvectoricons.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#ifndef _WIN32
#include <strings.h>
#define _stricmp strcasecmp
#endif
using namespace std;
int lookups;
auto lookup(const string& extension, bool directory) {
    ++lookups;
    return VectorIcons::ForExtension(extension, directory);
}
''' + companion + (icon + label).replace("VectorIcons::ForExtension(", "lookup(") + r'''
void referenceIcon(ImDrawList* drawList, const ImVec2& origin, float size, const filesystem::path& path,
                   bool isDirectory) {
    const auto visual = lookup(path.extension().generic_string(), isDirectory);
''' + icon[icon.index("        const ImVec2 maxCorner"):]+ r'''
template<class T> bool same(const ImVector<T>& a, const ImVector<T>& b) {
    return a.Size == b.Size && (!a.Size || !memcmp(a.Data, b.Data, a.Size * sizeof(T)));
}
int main() {
    ImDrawListSharedData shared;
    shared.CurveTessellationTol = 1.25f;
    shared.SetCircleTessellationMaxError(.30f);
    ImDrawList actual(&shared), expected(&shared);
    int cases = 0, oldCalls = 0, newCalls = 0, vertices = 0, indices = 0;
    for (const char* name : {"x.MATERIAL", "x.naiagara", "x.unabp", "x.una", "x.scene", "x.prefab",
            "x.PNG", "x.tiff", "x.glTF", "x.pmx", "x.hlsli", "x.slang", "x.ogg", "x.noise", "x.bin",
            "x.graph.JSON", "x.Graph.Recovery.json", "x.META", ".hidden", "noextension", "trailing.",
            "x.unusually_long_unknown_extension", "empty_name.png"}) {
        for (bool isDir : {false, true}) for (bool list : {false, true})
        for (float cellSize : {24.f, 40.f, 96.f}) for (bool ready : {false, true}) {
            if (isDir && ready) continue; // directory thumbnail handles are always empty
            const ImVec2 cellPosition(10, 20);
            const filesystem::path path = filesystem::path("asset/sub.dir") / name;
            AssetBrowserItem entries[] = {{path, string(name) == "empty_name.png" ? "" : name, "", isDir}};
            size_t i = 0;
            actual._ResetForNewFrame(); expected._ResetForNewFrame();
            lookups = 0;
''' + resolve.replace("VectorIcons::ForExtension(", "lookup(") + r'''
            if (!ready) { ''' + draw + r''' }
            const string got = list ? ''' + row_label + r''' : (isDir ? "" : ''' + tile_label + r''');
            newCalls += lookups;
            lookups = 0;
            const auto strip = lookup(path.extension().generic_string(), isDir);
            if (!ready) referenceIcon(&expected, cellPosition, cellSize, path, isDir);
            string want;
            if (list || !isDir) {
                want = !isDir && IsCompanionFile(entries[i].Name) ? "付属ファイル" :
                    lookup(path.extension().generic_string(), isDir).TypeName;
            }
            oldCalls += lookups;
            assert(visual.Color == strip.Color && visual.Glyph == strip.Glyph && got == want);
            assert(same(actual.VtxBuffer, expected.VtxBuffer) && same(actual.IdxBuffer, expected.IdxBuffer));
            assert(actual.CmdBuffer.Size == expected.CmdBuffer.Size);
            for (int cmd = 0; cmd < actual.CmdBuffer.Size; ++cmd)
                assert(actual.CmdBuffer[cmd].ElemCount == expected.CmdBuffer[cmd].ElemCount);
            vertices += actual.VtxBuffer.Size; indices += actual.IdxBuffer.Size;
            ++cases;
        }
    }
    printf("%d cells, %d vertices, %d indices identical; visual lookups %d -> %d\n",
           cases, vertices, indices, oldCalls, newCalls);
    return newCalls == cases && newCalls < oldCalls ? 0 : 1;
}
'''


def test_asset_browser_visual_reuse():
    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / "test.cpp").write_text(source, encoding="utf-8")
        units = [imgui / ("imgui" + suffix + ".cpp") for suffix in ("", "_draw", "_tables", "_widgets")]
        subprocess.run([os.getenv("CXX", "c++"), "-std=c++20", "-O1", f"-I{editor}", f"-I{imgui}", "test.cpp",
                        *units, "-o", "test"], cwd=work, check=True)
        subprocess.run([work / "test"], cwd=work, check=True)


if __name__ == "__main__":
    test_asset_browser_visual_reuse()
