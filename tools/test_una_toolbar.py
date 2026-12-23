"""Run python tools/test_una_toolbar.py with C++20 (MSVC x64 developer prompt on Windows).

Use the engine's ImGui, Code Space toolbar and row helpers without a GPU or OS
window. Stub actions outside the toolbar, including external editors and file I/O.
"""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
imgui = root / "External/ImGUI"


def section(file, begin, end):
    text = (root / "source/editor" / file).read_text(encoding="utf-8-sig")
    start = text.index(begin)
    return text[start:text.index(end, start)]


program = r"""
#include <imgui_internal.h>
#include <algorithm>
#include <cassert>
#include <cfloat>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
using EntityID = int;
constexpr EntityID g_kINVALID_ENTITY = -1;
constexpr wchar_t kUnaFileFilter[] = L"UNA";
struct CodeSpaceDiskSnapshot {};
struct ScriptComponent { std::string AssetPath; bool SyncWithAsset = false; };
struct {
    EntityID BoundEntity = g_kINVALID_ENTITY;
    std::filesystem::path StandaloneFilePath;
    std::string Buffer, StatusMessage;
    std::optional<CodeSpaceDiskSnapshot> DiskSnapshot;
    bool BufferDirty = false, CompileOk = true, ShowApiSidebar = true;
    int HighlightedHash = 0, PendingJumpByteOffset = 0;
    double StandaloneCompileAfter = 0, LastCompileMs = 1.25;
    std::vector<int> LiveDiagnostics;
} s_State;
namespace Registry { bool IsAlive(EntityID) { return false; } }
namespace World { std::string GetEntityName(EntityID) { return {}; } }
namespace ComponentManager {
    template<class> bool HasComponent(EntityID) { return false; }
    template<class> std::vector<EntityID> GetDenseEntities() { return {}; }
    template<class> auto& GetComponentUnchecked(EntityID) { static ScriptComponent c; return c; }
}
namespace UnaCodeSpaceWindow { void OpenForEntity(EntityID) {} }
namespace ProceduralIO { bool OpenFileDialog(const wchar_t*, std::filesystem::path&) { return false; } }
namespace Una::ApiCatalog {
    struct Sample { std::string Title, Code, Description; };
    std::vector<Sample> GetTemplates() { return {}; }
}
namespace ProjectManager {
    bool playing = false;
    bool IsPlaying() { return playing; }
    void TogglePlay() { playing = !playing; }
}
namespace EditorPreferences { void DrawCodeEditorSettingsContent() {} }
namespace Una::CodeSpace { struct TextChange { size_t Start, End; std::string Text; size_t Anchor, Cursor; }; }
void RequestChange(Una::CodeSpace::TextChange) {}
void ForgetDocumentPositions() {}
void DrawEditMenu() {}
void DrawGoMenu() {}
void RefreshSyntaxAndCompileCache(bool) {}
void SaveCurrentCodeToFile(bool) {}
void OpenCurrentCodeInVisualStudio() {}
void RememberWatchedFileTime() {}
std::string CodePathUtf8(const std::filesystem::path&) { return {}; }
bool ReadCodeSpaceSource(const std::filesystem::path&, std::string&, std::string&,
                         std::optional<CodeSpaceDiskSnapshot>&) { return false; }
""" + section("editorwidgets.cpp", "namespace EditorWidgets", "    void DrawSearchField(") + "}\n" + \
    section("unacodespacewindow.cpp", "    void DrawToolbar()", "    // InputTextMultiline") + r"""
int main() {
    for (float scale : {1.f, 1.5f, 2.f}) {
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = {4500, 1200};
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        for (auto path : {"C:/Windows/Fonts/YuGothM.ttc", "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"}) {
            if (std::filesystem::exists(path)) {
                io.Fonts->AddFontFromFileTTF(path, 16.f, nullptr, io.Fonts->GetGlyphRangesJapanese());
                break;
            }
        }
        if (io.Fonts->Fonts.empty()) io.Fonts->AddFontDefault();
        ImGui::GetStyle().ScaleAllSizes(scale);
        ImGui::GetStyle().FontScaleMain = scale;

        ImVec2 target;
        auto frame = [&](float width, bool focus = false) {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({10, 10});
            ImGui::SetNextWindowSize({width, 1000});
            ImGui::Begin("UNA Code Space###UnaCodeSpaceWindow");
            auto* win = ImGui::GetCurrentWindow();
            const auto start = ImGui::GetCursorScreenPos();
            const float right = start.x + ImGui::GetContentRegionAvail().x;
            if (focus) ImGui::SetKeyboardFocusHere(8); // target, seven buttons, then the sidebar
            DrawToolbar();
            assert(win->DC.CursorMaxPos.x <= right + 1);
            if (width == 4200) assert(ImGui::GetItemRectMin().y < start.y + ImGui::GetFrameHeight());
            if (!focus) {
                assert(GImGui->NavId == ImGui::GetID("サイドバー"));
                target = ImGui::WindowRectRelToAbs(win, win->NavRectRel[0]).GetCenter();
            }
            ImGui::End();
            ImGui::Render();
        };
        frame(4200, true);
        frame(4200);
        for (float width : {980.f, 640.f, 320.f, 640.f, 4200.f}) {
            s_State.StandaloneCompileAfter = 1;
            frame(width);
            s_State.StandaloneCompileAfter = 0;
            s_State.CompileOk = !s_State.CompileOk;
            ProjectManager::playing = !ProjectManager::playing;
            frame(width);
            // Click the widget at its new position, not its previous row.
            const bool before = s_State.ShowApiSidebar;
            io.AddMousePosEvent(target.x, target.y);
            frame(width);
            io.AddMouseButtonEvent(0, true);
            frame(width);
            io.AddMouseButtonEvent(0, false);
            frame(width);
            assert(s_State.ShowApiSidebar != before);
        }
        ImGui::DestroyContext();
    }
    std::puts("UNA toolbar: 15 resize, focus and click cases passed");
}
"""


def main():
    with tempfile.TemporaryDirectory(prefix="una-toolbar-") as work:
        Path(work, "test.cpp").write_text(program, encoding="utf-8")
        sources = [imgui / f"imgui{part}.cpp" for part in ("", "_draw", "_tables", "_widgets")]
        if os.name == "nt":
            command = ["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", f"/I{imgui}", "/Fe:test.exe"]
        else:
            command = ["c++", "-std=c++20", f"-I{imgui}", "-o", "test.exe"]
        subprocess.run([*command, "test.cpp", *sources], cwd=work, check=True)
        subprocess.run([Path(work, "test.exe")], cwd=work, check=True)


if __name__ == "__main__":
    main()
