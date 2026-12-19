"""Headless Field Studio UI checks using the shipped Dear ImGui sources.

Instrumentation only observes actual ImGui button rectangles. File dialogs are
doubles; EditorWorkspace and native graphics are not started.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    cxx = shlex.split(os.environ.get("CXX", "c++"))
    imgui = ROOT / "External" / "ImGUI"
    with tempfile.TemporaryDirectory(prefix="field-volume-studio-") as path:
        folder = Path(path)
        header = (ROOT / "source/editor/fieldvolumepreviewwindow.h").read_text(encoding="utf-8")
        if header.count('#include "imgui.h"') != 1 or 'ImGui::Button("レシピを保存")' not in header:
            raise RuntimeError("Field Studio source layout changed; refresh the observation adapter")
        (folder / "fieldvolumepreviewwindow.h").write_text(
            header.replace('#include "imgui.h"', '#include "imgui.h"\n#include "capture.h"')
                  .replace("ImGui::Button(", "ObserveButton("), encoding="utf-8")
        (folder / "capture.h").write_text("""
#pragma once
#include "imgui.h"
#include <string>
#include <unordered_map>
inline std::unordered_map<std::string, ImVec2> Observed;
inline bool ObserveButton(const char* label)
{
    const bool clicked = ImGui::Button(label);
    const auto lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
    Observed[label] = {(lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f};
    return clicked;
}
""", encoding="utf-8")
        executable = folder / "test"
        subprocess.run([*cxx, "-std=c++20", "-O2", "-pthread", "-I" + str(folder),
                        "-I" + str(ROOT / "source"), "-I" + str(imgui),
                        ROOT / "tools/test_field_volume_studio.cpp",
                        *(imgui / f"{unit}.cpp" for unit in
                          ("imgui", "imgui_draw", "imgui_widgets", "imgui_tables")),
                        "-o", executable], cwd=ROOT, check=True, timeout=180)
        subprocess.run([executable], cwd=folder, check=True, timeout=20)


if __name__ == "__main__":
    main()
