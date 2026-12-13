"""MSVC x64 developer prompt: python tools/editor_layout_test.py (no DX12 or saved ini)."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
editor = root / "source/editor"
imgui = root / "External/ImGUI"


def check_window_inventory():
    registry = (editor / "editorworkspaces.cpp").read_text(encoding="utf-8")
    debug = (editor / "editordebugwindows.cpp").read_text(encoding="utf-8")
    audit = (root / "Data/Docs/editor-window-audit.md").read_text(encoding="utf-8")
    ids = re.findall(r'registry\.RegisterWindow\(\{"([^"]+)"', registry)
    special = re.findall(r'\{"([a-z_]+)", "[^"]+", &m_Show', debug)
    rows = re.findall(r'^\| `([^`]+)` \| [^|]+ \| (領域|専用|独自)', audit, re.M)
    if not ids or ids != [name for name, mode in rows]:
        raise SystemExit("Window registry and audit differ. Check registered IDs and row order.")
    if sorted(special) != sorted(name for name, mode in rows if mode == "専用"):
        raise SystemExit("Check DrawRenderFeatureWindows against the audit.")
    print(f"Matched {len(ids)} registered windows, {len(special)} feature windows.", flush=True)


def section(file, begin, end):
    data = (editor / file).read_text(encoding="utf-8-sig")
    start = data.index(begin)
    return data[start:data.index(end, start)]


# Compile the production widgets against the engine's ImGui, omitting unrelated DX12/ECS code.
source = r"""
#include <imgui_internal.h>
#include "editoricons.h"
#include "editorpreferences.h"
#include <algorithm>
#include <cstdio>
#include <fstream>
using namespace std;
namespace EditorPreferences {
    Settings g_Settings;
    Settings& Get() { return g_Settings; }
    ImVec4 Accent() { return ImVec4(1, .65f, .2f, 1); }
    ImU32 AccentU32(float) { return IM_COL32_WHITE; }
    ImU32 AxisColor(int, float) { return IM_COL32_WHITE; }
""" + section("editorpreferences.cpp", "float PropertyLabelWidth(", "const char* ViewModeName(") + """
}
namespace EditorWidgets {
""" + section("editorwidgets.h", "enum class InspectorCategory", "inline constexpr float kRadToDeg") + \
    section("editorwidgets.cpp", "namespace EditorWidgets", "void DrawUpscaleControls()").split("{", 1)[1] + \
    section("editorwidgets.cpp", "bool ResetButton(", "    namespace") + \
    section("editorwidgets.cpp", "void DrawInspectorFilterBar(", "bool InspectorSection(") + \
    section("editorwidgets.cpp", "bool DrawAxisFloat3(const char* label, float*", "bool DrawAxisFloat3(const char* label, XMFLOAT3") + """
}
namespace EditorProps {
""" + section("editorqol.cpp", "std::string RowLabel(", "bool DragFloat(") + r"""
}
static int failures;
#define CHECK(condition) do { if (!(condition)) { ++failures; \
    printf("FAIL %.1fx %d px: %s\n", scale, width, #condition); } } while (false)
int main() {
    for (float scale : {1.f, 1.5f, 2.f}) {
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1280, 1100);
        // Match Japanese glyph metrics when the editor's default Windows font is installed.
        const char* font = "C:/Windows/Fonts/YuGothM.ttc";
        if (std::ifstream f{font, std::ios::binary}) {
            f.close();
            io.Fonts->AddFontFromFileTTF(font, 16.f, nullptr, io.Fonts->GetGlyphRangesJapanese());
        } else {
            io.Fonts->AddFontDefault();
        }
        io.Fonts->Build();
        ImGui::GetStyle().ScaleAllSizes(scale);
        ImGui::GetStyle().FontScaleMain = scale;
        EditorPreferences::Get().UiScale = scale;
        for (int width : {120, 180, 280, 640}) {
            ImGui::NewFrame();
            ImGui::SetNextWindowSize(ImVec2(float(width), 980));
            ImGui::Begin("Layout");
            const auto start = ImGui::GetCursorScreenPos();
            const float available = ImGui::GetContentRegionAvail().x;
            const float right = start.x + available;
            auto name = EditorProps::RowLabel("Height##units");
            CHECK(name == "##Height##units");
            if (width == 120) CHECK(ImGui::GetCursorScreenPos().y > start.y);
            if (width == 640) CHECK(ImGui::GetCursorScreenPos().y == start.y);
            float value = 0;
            ImGui::DragFloat(name.c_str(), &value);
            CHECK(ImGui::GetItemRectMax().x <= right + 1);
            CHECK(EditorProps::RowLabel("##hidden") == "##hidden");
            ImGui::SetNextItemWidth(37);
            name = EditorProps::RowLabel("Length");
            CHECK(ImGui::CalcItemWidth() == 37);
            ImGui::DragFloat(name.c_str(), &value);
            ImGui::SameLine();
            CHECK(EditorProps::RowLabel("Inline") == "Inline");
            ImGui::Dummy(ImVec2(1, 1));
            float v[3] = {1, 2, 3}, defaults[3] = {};
            EditorWidgets::DrawAxisFloat3("Position", v, 1, 0, 10, defaults);
            CHECK(ImGui::GetItemRectMax().x <= right + 1);
            CHECK(v[0] == 1 && v[1] == 2 && v[2] == 3);
            EditorWidgets::DrawInspectorFilterBar();
            CHECK(ImGui::GetCurrentWindow()->DC.CursorMaxPos.x <= right + 1);
            ImGui::Button("A");
            const auto first = ImGui::GetItemRectMin();
            const auto firstBottom = ImGui::GetItemRectMax().y;
            EditorWidgets::NextButtonOnRow("B##NotPartOfTheButtonWidth");
            ImGui::SmallButton("B##NotPartOfTheButtonWidth");
            // SmallButton aligns the text baseline, so its upper edge is lower than a regular button.
            if (width >= 280) CHECK(ImGui::GetItemRectMin().y < firstBottom && ImGui::GetItemRectMin().x > first.x);
            EditorWidgets::NextCheckboxOnRow("Find");
            bool find = true;
            ImGui::Checkbox("Find", &find);
            if (width == 640) CHECK(ImGui::GetItemRectMin().y == first.y);
            if (width == 120 && scale > 1.f) CHECK(ImGui::GetItemRectMin().y > first.y);
            CHECK(find);
            if (ImGui::BeginTable("Table", 1)) {
                ImGui::TableNextColumn();
                CHECK(EditorProps::RowLabel("Cell") == "Cell");
                ImGui::EndTable();
            }
            ImGui::End();
            ImGui::Render();
        }
        ImGui::DestroyContext();
    }
    printf("12 panel layouts, %d failures\n", failures);
    return failures != 0;
}
"""

check_window_inventory()
if not shutil.which("cl"):
    raise SystemExit("Use an x64 Visual Studio developer prompt.")
with tempfile.TemporaryDirectory(prefix="editor-layout-") as work:
    Path(work, "layout.cpp").write_text(source, encoding="utf-8")
    files = [imgui / f"imgui{name}.cpp" for name in ("", "_draw", "_tables", "_widgets")]
    subprocess.run(["cl", "/nologo", "/EHsc", "/std:c++20", "/utf-8", f"/I{imgui}", f"/I{editor}",
                    "layout.cpp", *files, "/Fe:layout.exe"], cwd=work, check=True)
    raise SystemExit(subprocess.run([Path(work, "layout.exe")], cwd=work).returncode)
